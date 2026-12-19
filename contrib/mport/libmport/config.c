/* SPDX-License-Identifier: BSD-2-Clause */

#include <sys/stat.h>
#include <archive_entry.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <sha256.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mport.h"
#include "mport_private.h"

struct config_file {
	/*@only@*/ /*@null@*/ char *bytes;
	size_t length;
	struct stat st;
	int fd;
};

int
mport_config_path(/*@notnull@*/ const char *cwd, /*@notnull@*/ const char *asset,
    /*@out@*/ char *path, size_t size)
{
	int n;

	if (asset[0] == '\0')
		RETURN_ERROR(MPORT_ERR_FATAL, "Empty file asset path");
	if (asset[0] == '/')
		n = snprintf(path, size, "%s", asset);
	else
		n = snprintf(path, size, "%s/%s", strcmp(cwd, "/") == 0 ? "" : cwd, asset);
	if (n < 0 || (size_t)n >= size || path[0] != '/')
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid file asset path");

	for (const char *start = path + 1;;) {
		size_t len = strcspn(start, "/");
		if (len == 0 || len > NAME_MAX || (len == 1 && start[0] == '.') ||
		    (len == 2 && start[0] == '.' && start[1] == '.'))
			RETURN_ERRORX(MPORT_ERR_FATAL, "Noncanonical file asset path %s", path);
		if (start[len] == '\0')
			return MPORT_OK;
		start += len + 1;
	}
}

/* Walk parent directories without following symlinks in the target. */
static int
config_parent(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *path,
    /*@out@*/ char *name)
{
	char components[FILENAME_MAX];
	char *cursor, *part;
	int fd;

	if (mport_config_path("/", path, components, sizeof(components)) != MPORT_OK) {
		errno = EINVAL;
		return -1;
	}
	fd = fcntl(mport->rootfd, F_DUPFD_CLOEXEC, 0);
	if (fd == -1)
		return -1;
	cursor = components + 1;
	while ((part = strsep(&cursor, "/")) != NULL) {
		if (cursor == NULL) {
			strlcpy(name, part, NAME_MAX + 1);
			return fd;
		}
		int next = openat(fd, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (next == -1) {
			int error = errno;
			close(fd);
			errno = error;
			return -1;
		}
		close(fd);
		fd = next;
	}
	close(fd);
	errno = EINVAL;
	return -1;
}

static bool
same_stat(const struct stat *a, const struct stat *b)
{
	return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
	    a->st_nlink == b->st_nlink && a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
	    a->st_ctim.tv_nsec == b->st_ctim.tv_nsec && a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
	    a->st_mtim.tv_nsec == b->st_mtim.tv_nsec;
}

static int
read_config(int dirfd, /*@notnull@*/ const char *name, /*@out@*/ struct config_file *file)
{
	struct stat after;
	size_t pos = 0;

	*file = (struct config_file) { .fd = -1 };
	file->fd = openat(dirfd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (file->fd == -1)
		return errno == ENOENT ? 0 : -1;
	if (fstat(file->fd, &file->st) == -1)
		return -1;
	if (!S_ISREG(file->st.st_mode) || file->st.st_nlink != 1) {
		errno = EINVAL;
		return -1;
	}
	if (file->st.st_size > MPORT_CONFIG_MAX)
		return 0;
	file->length = (size_t)file->st.st_size;
	file->bytes = malloc(file->length + 1);
	if (file->bytes == NULL)
		return -1;

	while (pos < file->length) {
		ssize_t n = read(file->fd, file->bytes + pos, file->length - pos);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			if (n == 0)
				errno = EAGAIN;
			return -1;
		}
		pos += (size_t)n;
	}
	if (fstat(file->fd, &after) == -1)
		return -1;
	if (!same_stat(&file->st, &after)) {
		errno = EAGAIN;
		return -1;
	}
	return 0;
}

static void
close_config(struct config_file *file)
{
	if (file->fd != -1)
		close(file->fd);
	free(file->bytes);
}

static bool
still_current(int dirfd, const char *name, const struct config_file *live)
{
	struct stat current;
	int ret = fstatat(dirfd, name, &current, AT_SYMLINK_NOFOLLOW);

	if (live->fd == -1)
		return ret == -1 && errno == ENOENT;
	return ret == 0 && same_stat(&current, &live->st);
}

static bool
same_bytes(/*@null@*/ const void *a, size_t alen, /*@null@*/ const void *b, size_t blen)
{
	return alen == blen && (alen == 0 || memcmp(a, b, alen) == 0);
}

static int
publish_config(int dirfd, const char *name, const struct config_file *live, const char *bytes,
    size_t length, uid_t uid, gid_t gid, mode_t mode,
    /*@null@*/ char *candidate)
{
	char temp[40];
	size_t pos = 0;
	int fd, saved, result = -1;

	int printed = snprintf(temp, sizeof(temp), ".mport.%08x%08x", arc4random(), arc4random());
	if (printed < 0 || (size_t)printed >= sizeof(temp)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	fd = openat(dirfd, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd == -1)
		return -1;
	while (pos < length) {
		ssize_t n = write(fd, bytes + pos, length - pos);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			if (n == 0)
				errno = EIO;
			goto done;
		}
		pos += (size_t)n;
	}
	if (fchown(fd, uid, gid) == -1 || fchmod(fd, mode) == -1 || fsync(fd) == -1)
		goto done;
	if (!still_current(dirfd, name, live)) {
		errno = EAGAIN;
		goto done;
	}

	if (candidate != NULL) {
		printed = snprintf(candidate, NAME_MAX + 1, "%s.mportnew", name);
		if (printed < 0)
			goto done;
		if (printed > NAME_MAX || linkat(dirfd, temp, dirfd, candidate, 0) == -1) {
			if (printed <= NAME_MAX && errno != EEXIST)
				goto done;
			printed = snprintf(candidate, NAME_MAX + 1, "%s.mportnew", temp);
			if (printed < 0 || printed > NAME_MAX ||
			    linkat(dirfd, temp, dirfd, candidate, 0) == -1)
				goto done;
		}
	} else if (live->fd == -1) {
		/* A new destination must not overwrite a concurrent local file. */
		if (linkat(dirfd, temp, dirfd, name, 0) == -1)
			goto done;
	} else if (renameat(dirfd, temp, dirfd, name) == -1) {
		goto done;
	}
	result = 0;

done:
	saved = errno;
	(void)unlinkat(dirfd, temp, 0);
	close(fd);
	if (result == 0)
		return fsync(dirfd);
	errno = saved;
	return result;
}

static int
record_config(/*@notnull@*/ sqlite3 *db, /*@notnull@*/ const char *path,
    /*@notnull@*/ const char *pkg, /*@notnull@*/ const char *bytes, size_t length,
    /*@null@*/ const char *candidate)
{
	sqlite3_stmt *stmt = NULL;

	if (mport_db_prepare(db, &stmt,
		"INSERT INTO config_files (path,pkg,pristine,candidate) VALUES (%Q,%Q,?1,?2) "
		"ON CONFLICT(path) DO UPDATE SET ancestor=CASE WHEN ?2 IS NULL THEN NULL "
		"ELSE config_files.pristine END, pristine=?1, candidate=?2",
		path, pkg) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	int ret = sqlite3_bind_blob(stmt, 1, bytes, (int)length, SQLITE_STATIC);
	if (ret == SQLITE_OK)
		ret = sqlite3_bind_text(stmt, 2, candidate, -1, SQLITE_STATIC);
	if (ret == SQLITE_OK)
		ret = sqlite3_step(stmt);
	sqlite3_finalize(stmt);
	if (ret != SQLITE_DONE)
		RETURN_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
	return MPORT_OK;
}

int
mport_config_install(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ mportBundleRead *bundle,
    /*@notnull@*/ struct archive_entry *entry, /*@notnull@*/ const char *pkg,
    /*@notnull@*/ const char *path, /*@notnull@*/ const mportAssetListEntry *asset, bool dry_run)
{
	char name[NAME_MAX + 1], candidate[NAME_MAX + 1], candidate_path[FILENAME_MAX];
	char digest[65];
	struct config_file live = { .fd = -1 };
	sqlite3_stmt *stmt = NULL;
	/*@only@*/ char *incoming = NULL, *merged = NULL;
	/*@observer@*/ const char *base = NULL;
	size_t length, baselen = 0, mergedlen = 0, pos = 0;
	bool managed = false, keep = false, conflict = false;
	int dirfd = -1, rc, result = MPORT_ERR_FATAL;
	const char *decision = "install default";

	if (!mport->systemTransaction || archive_entry_filetype(entry) != AE_IFREG ||
	    archive_entry_hardlink(entry) != NULL || archive_entry_size(entry) < 0 ||
	    archive_entry_size(entry) > MPORT_CONFIG_MAX || strlen(asset->checksum) != 64)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Invalid configuration payload for %s", path);

	length = (size_t)archive_entry_size(entry);
	incoming = malloc(length + 1);
	if (incoming == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory");
	while (pos < length) {
		la_ssize_t n = archive_read_data(bundle->archive, incoming + pos, length - pos);
		if (n <= 0) {
			SET_ERRORX(
			    MPORT_ERR_FATAL, "Incomplete configuration payload for %s", path);
			goto done;
		}
		pos += (size_t)n;
	}
	SHA256_Data((const unsigned char *)incoming, length, digest);
	if (strcmp(digest, asset->checksum) != 0) {
		SET_ERRORX(MPORT_ERR_FATAL, "Invalid configuration digest for %s", path);
		goto done;
	}

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT pkg,pristine,candidate FROM config_files WHERE path=%Q", path) != MPORT_OK)
		goto done;
	rc = sqlite3_step(stmt);
	if (rc == SQLITE_ROW) {
		if (strcmp((const char *)sqlite3_column_text(stmt, 0), pkg) != 0 ||
		    sqlite3_column_type(stmt, 2) != SQLITE_NULL) {
			SET_ERRORX(MPORT_ERR_FATAL,
			    "Configuration ownership or pending conflict at %s", path);
			goto done;
		}
		managed = true;
		base = sqlite3_column_blob(stmt, 1);
		baselen = sqlite3_column_bytes(stmt, 1);
	} else if (rc != SQLITE_DONE) {
		SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		goto done;
	}

	dirfd = config_parent(mport, path, name);
	if ((dirfd == -1 && (!dry_run || errno != ENOENT)) ||
	    (dirfd != -1 && read_config(dirfd, name, &live) == -1)) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Cannot inspect configuration %s: %s", path, strerror(errno));
		goto done;
	}
	if (live.fd != -1) {
		if ((live.bytes != NULL && same_bytes(live.bytes, live.length, incoming, length)) ||
		    (managed && same_bytes(base, baselen, incoming, length))) {
			keep = true;
			decision = "keep live file";
		} else if (!managed || live.bytes == NULL) {
			conflict = true;
		} else if (!same_bytes(base, baselen, live.bytes, live.length)) {
			rc = mport_config_merge(base == NULL ? "" : base, baselen, live.bytes,
			    live.length, incoming, length, &merged, &mergedlen);
			if (rc < 0) {
				SET_ERRORX(MPORT_ERR_FATAL, "Cannot merge configuration %s", path);
				goto done;
			}
			conflict = rc > 0;
			decision = "merge local changes";
		}
	}
	sqlite3_finalize(stmt);
	stmt = NULL;
	if (conflict)
		decision = "preserve live file and save .mportnew";
	if (dry_run) {
		mport_call_msg_cb(mport, "%s: %s", path, decision);
		result = MPORT_OK;
		goto done;
	}

	candidate_path[0] = '\0';
	if (!keep) {
		uid_t uid = archive_entry_uid(entry);
		gid_t gid = archive_entry_gid(entry);
		mode_t mode = archive_entry_perm(entry);
		if (asset->owner[0] != '\0') {
			const struct passwd *pw = getpwnam(asset->owner);
			if (pw == NULL) {
				SET_ERRORX(MPORT_ERR_FATAL, "Unknown configuration owner %s",
				    asset->owner);
				goto done;
			}
			uid = pw->pw_uid;
		}
		if (asset->group[0] != '\0') {
			const struct group *gr = getgrnam(asset->group);
			if (gr == NULL) {
				SET_ERRORX(MPORT_ERR_FATAL, "Unknown configuration group %s",
				    asset->group);
				goto done;
			}
			gid = gr->gr_gid;
		}
		if (asset->mode[0] != '\0') {
			void *set = setmode(asset->mode);
			if (set == NULL) {
				SET_ERRORX(
				    MPORT_ERR_FATAL, "Invalid configuration mode for %s", path);
				goto done;
			}
			mode = getmode(set, mode);
			free(set);
		}
		if (conflict)
			mode &= 0600;
		else if (merged != NULL)
			mode &= live.st.st_mode & ALLPERMS;
		if (publish_config(dirfd, name, &live, merged == NULL ? incoming : merged,
			merged == NULL ? length : mergedlen, uid, gid, mode,
			conflict ? candidate : NULL) == -1) {
			SET_ERRORX(MPORT_ERR_FATAL, "Cannot publish configuration %s: %s", path,
			    strerror(errno));
			goto done;
		}
		if (conflict) {
			int size = snprintf(candidate_path, sizeof(candidate_path), "%.*s%s",
			    (int)(strlen(path) - strlen(name)), path, candidate);
			if (size < 0 || (size_t)size >= sizeof(candidate_path)) {
				SET_ERRORX(MPORT_ERR_FATAL,
				    "Configuration candidate path is too long: %s", path);
				goto done;
			}
			mport_call_msg_cb(mport, "%s: review %s", path, candidate_path);
		}
	}
	result =
	    record_config(mport->db, path, pkg, incoming, length, conflict ? candidate_path : NULL);

done:
	sqlite3_finalize(stmt);
	close_config(&live);
	if (dirfd != -1)
		close(dirfd);
	free(merged);
	free(incoming);
	return result;
}

static int
inspect_registered_config(
    /*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *path, bool remove, bool resolve)
{
	char name[NAME_MAX + 1];
	sqlite3_stmt *stmt = NULL;
	struct config_file live = { .fd = -1 };
	int dirfd = -1, result = MPORT_ERR_FATAL;
	bool pending, modified;

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT pristine,candidate FROM config_files WHERE path=%Q", path) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	int rc = sqlite3_step(stmt);
	if (rc != SQLITE_ROW) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Missing or unreadable configuration record for %s", path);
		goto done;
	}
	pending = sqlite3_column_type(stmt, 1) != SQLITE_NULL;
	dirfd = config_parent(mport, path, name);
	if ((dirfd == -1 && errno != ENOENT) ||
	    (dirfd != -1 && read_config(dirfd, name, &live) == -1)) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Cannot inspect configuration %s: %s", path, strerror(errno));
		goto done;
	}
	modified = live.bytes == NULL ||
	    !same_bytes(live.bytes, live.length, sqlite3_column_blob(stmt, 0),
		sqlite3_column_bytes(stmt, 0));

	if (resolve) {
		if (!pending || live.fd == -1 || live.bytes == NULL) {
			SET_ERRORX(
			    MPORT_ERR_FATAL, "No readable configuration to resolve at %s", path);
			goto done;
		}
	} else if (remove) {
		if (pending) {
			SET_ERRORX(MPORT_ERR_FATAL,
			    "Resolve pending configuration at %s before removal", path);
			goto done;
		}
		if (!modified && (funlinkat(dirfd, name, live.fd, 0) == -1 || fsync(dirfd) == -1)) {
			SET_ERRORX(MPORT_ERR_FATAL, "Cannot remove obsolete configuration %s: %s",
			    path, strerror(errno));
			goto done;
		}
		if (modified && live.fd != -1)
			mport_call_msg_cb(mport, "Preserving obsolete configuration %s", path);
	} else if (pending) {
		mport_call_msg_cb(mport, "Pending configuration: %s (%s)", path,
		    (const char *)sqlite3_column_text(stmt, 1));
	} else if (live.fd == -1) {
		mport_call_msg_cb(mport, "Missing configuration: %s", path);
	} else if (modified) {
		mport_call_msg_cb(mport, "Locally modified configuration: %s", path);
	}

	sqlite3_finalize(stmt);
	stmt = NULL;
	if (remove)
		result = mport_db_do(mport->db, "DELETE FROM config_files WHERE path=%Q", path);
	else if (resolve)
		result = mport_db_do(mport->db,
		    "UPDATE config_files SET ancestor=NULL,candidate=NULL WHERE path=%Q", path);
	else
		result = MPORT_OK;

done:
	sqlite3_finalize(stmt);
	close_config(&live);
	if (dirfd != -1)
		close(dirfd);
	return result;
}

int
mport_config_cleanup(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *path, bool keep)
{
	if (keep)
		return MPORT_OK;
	return inspect_registered_config(mport, path, true, false);
}

int
mport_config_verify(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *path)
{
	return inspect_registered_config(mport, path, false, false);
}

int
mport_config_resolve(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *path)
{
	return inspect_registered_config(mport, path, false, true);
}
