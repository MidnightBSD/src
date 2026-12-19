/* SPDX-License-Identifier: BSD-2-Clause */

#include <sys/file.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <archive_entry.h>
#include <ctype.h>
#include <dirent.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <kenv.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <grp.h>
#include <pwd.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mport.h"
#include "mport_private.h"

#define CATALOG_MAX 65536
#define PACKAGE_LIMIT 128
#define UPDATE_STATE "system_upgrade_state"
#define EMPTY_DIR "/var/empty"
#define BECTL "/sbin/bectl"
#define UFS_STAGE MPORT_INST_DIR "/system-ufs"
#define UFS_TRIAL "/boot/mport-kernel."
#define UFS_TOKEN "mport.ufs_token"
#define UFS_TOKEN_LENGTH 32
#define UFS_TOKEN_BYTES (UFS_TOKEN_LENGTH / 2)
#define KERNEL_DIR "/boot/kernel"
#define KERNEL_OLD "/boot/kernel.old"

struct system_item {
	/*@only@*/ mportPackageMeta *pkg;
	int fd;
	bool installed;
	bool changed;
	bool kernel_only;
};

static int
save_catalog(int dir, /*@notnull@*/ const char *contents, size_t length,
    /*@notnull@*/ const unsigned char *sig, size_t siglen, /*@notnull@*/ EVP_PKEY *public)
{
	const char *const filenames[] = { "catalog", "catalog.sig", "key.pem" };

	for (size_t i = 0; i < nitems(filenames); i++) {
		int fd = openat(
		    dir, filenames[i], O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (fd == -1)
			RETURN_ERRORX(
			    MPORT_ERR_FATAL, "Cannot save %s: %s", filenames[i], strerror(errno));
		FILE *fp = fdopen(fd, "w");
		if (fp == NULL) {
			close(fd);
			RETURN_ERROR(MPORT_ERR_FATAL, "Cannot open saved system catalog stream");
		}
		bool written;
		switch (i) {
		case 0:
			written = fwrite(contents, 1, length, fp) == length;
			break;
		case 1:
			written = fwrite(sig, 1, siglen, fp) == siglen;
			break;
		default:
			written = PEM_write_PUBKEY(fp, public) == 1;
			break;
		}
		bool synced = written && fflush(fp) == 0 && fsync(fd) == 0;
		if (fclose(fp) != 0 || !synced)
			RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot save %s", filenames[i]);
	}
	return MPORT_OK;
}

static int
verify_catalog(/*@notnull@*/ const char *catalog, /*@notnull@*/ const char *signature,
    /*@notnull@*/ const char *key, int cache, /*@out@*/ char **contents)
{
	unsigned char sig[8192];
	char *data = NULL;
	FILE *fp = NULL, *sf = NULL, *kf = NULL;
	EVP_PKEY *public = NULL;
	EVP_MD_CTX *ctx = NULL;
	size_t bytes, siglen;
	int result = MPORT_ERR_FATAL;

	*contents = NULL;
	fp = fopen(catalog, "re");
	sf = fopen(signature, "re");
	kf = fopen(key, "re");
	if (fp == NULL || sf == NULL || kf == NULL) {
		SET_ERRORX(MPORT_ERR_FATAL, "Cannot open system catalog, signature, or key: %s",
		    strerror(errno));
		goto done;
	}
	data = malloc(CATALOG_MAX + 1);
	if (data == NULL) {
		SET_ERROR(MPORT_ERR_FATAL, "Out of memory");
		goto done;
	}
	bytes = fread(data, 1, CATALOG_MAX, fp);
	siglen = fread(sig, 1, sizeof(sig), sf);
	if (!feof(fp) || ferror(fp) || !feof(sf) || ferror(sf) || bytes == 0 || siglen == 0 ||
	    memchr(data, '\0', bytes) != NULL || data[bytes - 1] != '\n') {
		SET_ERROR(MPORT_ERR_FATAL, "Invalid system catalog or signature size");
		goto done;
	}
	public = PEM_read_PUBKEY(kf, NULL, NULL, NULL);
	ctx = EVP_MD_CTX_new();
	if (public == NULL || ctx == NULL ||
	    EVP_DigestVerifyInit(ctx, NULL, EVP_sha256(), NULL, public) != 1 ||
	    EVP_DigestVerify(ctx, sig, siglen, (const unsigned char *)data, bytes) != 1) {
		SET_ERROR(MPORT_ERR_FATAL, "System catalog signature verification failed");
		goto done;
	}
	if (cache != -1 && save_catalog(cache, data, bytes, sig, siglen, public) != MPORT_OK)
		goto done;
	data[bytes] = '\0';
	*contents = data;
	data = NULL;
	result = MPORT_OK;

done:
	if (fp != NULL)
		(void)fclose(fp);
	if (sf != NULL)
		(void)fclose(sf);
	if (kf != NULL)
		(void)fclose(kf);
	EVP_MD_CTX_free(ctx);
	EVP_PKEY_free(public);
	free(data);
	return result;
}

/* Stage a private copy so a published repository can change during an update. */
static int
stage_bundle(int source, int cache, /*@notnull@*/ const char *name,
    /*@notnull@*/ const char *digest,
    /*@out@*/ int *staged)
{
	char tmp[] = "/tmp/mport-system.XXXXXXXX";
	int input = -1, output = -1, result = MPORT_ERR_FATAL;
	struct stat st;

	*staged = -1;
	input = openat(source, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (input == -1 || fstat(input, &st) == -1 || !S_ISREG(st.st_mode)) {
		SET_ERRORX(MPORT_ERR_FATAL, "Missing or invalid system bundle %s", name);
		goto done;
	}
	if (cache == -1) {
		output = mkstemp(tmp);
		if (output != -1 &&
		    (unlink(tmp) == -1 || fcntl(output, F_SETFD, FD_CLOEXEC) == -1)) {
			close(output);
			output = -1;
		}
	} else {
		output =
		    openat(cache, name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	}
	if (output == -1) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Cannot create private bundle stage: %s", strerror(errno));
		goto done;
	}
	if (mport_copy_fd(input, output) != MPORT_OK)
		goto done;
	if (!mport_verify_hash_fd(output, digest)) {
		SET_ERRORX(MPORT_ERR_FATAL, "System bundle digest mismatch: %s", name);
		goto done;
	}
	if (cache != -1 && fsync(output) == -1) {
		SET_ERRORX(MPORT_ERR_FATAL, "Cannot sync saved system bundle %s: %s", name,
		    strerror(errno));
		goto done;
	}
	*staged = output;
	output = -1;
	result = MPORT_OK;

done:
	if (input != -1)
		close(input);
	if (output != -1)
		close(output);
	return result;
}

static bool
valid_name(/*@notnull@*/ const char *s)
{
	if (s[0] == '\0' || s[0] == '.' || s[0] == '+' || strlen(s) > NAME_MAX)
		return false;
	for (; *s != '\0'; s++) {
		if (!isascii((unsigned char)*s) ||
		    (!isalnum((unsigned char)*s) && strchr("_.+,-", *s) == NULL))
			return false;
	}
	return true;
}

static int
open_bundle(/*@notnull@*/ mportInstance *mport, int fd, /*@out@*/ mportBundleRead **out)
{
	*out = mport_bundle_read_new();
	if (*out == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory");
	(*out)->system = true;
	if (mport_bundle_read_init_fd(*out, fd) != MPORT_OK ||
	    mport_bundle_read_prep_for_install(mport, *out) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	return MPORT_OK;
}

enum system_file_kind {
	SYSTEM_DIRECTORY,
	SYSTEM_REGULAR,
	SYSTEM_SYMLINK,
	SYSTEM_HARDLINK,
	SYSTEM_CONFIG
};

static int
check_target_path(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *path,
    enum system_file_kind kind, /*@out@*/ struct stat *current, /*@out@*/ bool *exists)
{
	struct stat root, st;
	char *component, *cursor, copy[FILENAME_MAX];
	int fd;

	*exists = false;
	*current = (struct stat) { 0 };
	if (strcmp(path, MPORT_INST_DIR) == 0 || mport_starts_with(MPORT_INST_DIR "/", path) ||
	    strcmp(path, "/dev") == 0 || mport_starts_with("/dev/", path) ||
	    strcmp(path, KERNEL_OLD) == 0 || mport_starts_with(KERNEL_OLD "/", path) ||
	    mport_starts_with(KERNEL_OLD ".", path) || mport_starts_with(UFS_TRIAL, path) ||
	    strcmp(path, "/boot/nextboot.conf") == 0)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Reserved system path %s", path);
	if (fstat(mport->rootfd, &root) == -1)
		RETURN_ERROR(MPORT_ERR_FATAL, strerror(errno));
	fd = fcntl(mport->rootfd, F_DUPFD_CLOEXEC, 0);
	if (fd == -1)
		RETURN_ERROR(MPORT_ERR_FATAL, strerror(errno));

	strlcpy(copy, path + 1, sizeof(copy));
	cursor = copy;
	while ((component = strsep(&cursor, "/")) != NULL) {
		if (fstatat(fd, component, &st, AT_SYMLINK_NOFOLLOW) == -1) {
			int error = errno;
			close(fd);
			if (error == ENOENT)
				return MPORT_OK;
			RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot inspect system path %s: %s", path,
			    strerror(error));
		}
		if (st.st_dev != root.st_dev)
			break;
		if (cursor == NULL) {
			close(fd);
			mode_t expected = S_IFREG;
			if (kind == SYSTEM_DIRECTORY)
				expected = S_IFDIR;
			else if (kind == SYSTEM_SYMLINK)
				expected = S_IFLNK;
			if ((st.st_mode & S_IFMT) != expected ||
			    (kind == SYSTEM_CONFIG && st.st_nlink != 1))
				RETURN_ERRORX(MPORT_ERR_FATAL,
				    "Cannot inspect system path %s: shared filesystem or unexpected file type",
				    path);
			*current = st;
			*exists = true;
			return MPORT_OK;
		}
		int next = openat(fd, component, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
		int error = errno;
		close(fd);
		if (next == -1)
			RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot inspect system path %s: %s", path,
			    strerror(error));
		fd = next;
	}
	close(fd);
	RETURN_ERRORX(MPORT_ERR_FATAL,
	    "Cannot inspect system path %s: shared filesystem or unexpected file type", path);
}

/* Preserve relative and absolute base links without traversing them at install time. */
static bool
valid_symlink(/*@notnull@*/ struct archive_entry *entry, /*@notnull@*/ const char *path)
{
	const char *target = archive_entry_symlink(entry);
	unsigned depth = 0;

	if (target == NULL || *target == '\0' || strlen(target) >= FILENAME_MAX ||
	    archive_entry_hardlink(entry) != NULL || archive_entry_filetype(entry) != AE_IFLNK ||
	    archive_entry_size(entry) != 0)
		return false;
	if (*target != '/') {
		for (const char *p = path + 1; *p != '\0'; p++) {
			if (*p == '/')
				depth++;
		}
	}
	for (const char *p = target; *p != '\0';) {
		size_t len = strcspn(p, "/");
		if (len == 2 && p[0] == '.' && p[1] == '.') {
			if (depth == 0)
				return false;
			depth--;
		} else if (len != 0 && !(len == 1 && p[0] == '.')) {
			depth++;
		}
		p += len;
		if (*p == '/')
			p++;
	}
	return true;
}

static bool
live_payload_matches(/*@notnull@*/ const char *path, enum system_file_kind kind,
    /*@notnull@*/ const char *digest)
{
	if (kind == SYSTEM_SYMLINK) {
		char target[FILENAME_MAX], actual[65];
		ssize_t n = readlink(path, target, sizeof(target));
		if (n < 0 || (size_t)n >= sizeof(target))
			return false;
		target[n] = '\0';
		mport_system_link_digest(target, actual);
		return strcmp(actual, digest) == 0;
	}

	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
	if (fd == -1)
		return false;
	bool match = mport_verify_hash_fd(fd, digest);
	close(fd);
	return match;
}

static int
verify_payload(/*@notnull@*/ mportBundleRead *bundle, /*@notnull@*/ const char *path,
    /*@notnull@*/ const char *expected)
{
	EVP_MD_CTX *ctx = EVP_MD_CTX_new();
	unsigned char digest[32];
	bool ok = false;

	if (ctx != NULL && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1) {
		unsigned char buffer[65536];
		la_ssize_t n;

		while ((n = archive_read_data(bundle->archive, buffer, sizeof(buffer))) > 0) {
			if (EVP_DigestUpdate(ctx, buffer, (size_t)n) != 1)
				break;
		}
		ok = n == 0 && EVP_DigestFinal_ex(ctx, digest, NULL) == 1;
	}
	EVP_MD_CTX_free(ctx);
	if (ok) {
		static const char digits[] = "0123456789abcdef";
		char hex[65];

		for (size_t i = 0; i < sizeof(digest); i++) {
			hex[2 * i] = digits[digest[i] >> 4];
			hex[2 * i + 1] = digits[digest[i] & 0xf];
		}
		hex[2 * sizeof(digest)] = '\0';
		ok = strcmp(hex, expected) == 0;
	}
	if (!ok)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Invalid system payload digest for %s", path);
	return MPORT_OK;
}

static int
inspect_assets(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ mportBundleRead *bundle,
    /*@notnull@*/ struct system_item *item, bool preview)
{
	sqlite3_stmt *stmt = NULL;
	struct archive_entry *entry;
	char path[FILENAME_MAX];
	int result = MPORT_ERR_FATAL, rc;
	const char *pkg = item->pkg->name;
	item->kernel_only = true;

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT type,data,checksum,owner,grp,mode FROM stub.assets WHERE pkg=%Q ORDER BY rowid",
		pkg) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
		mportAssetListEntry asset = { 0 };
		const char *data = (const char *)sqlite3_column_text(stmt, 1);
		const char *digest = (const char *)sqlite3_column_text(stmt, 2);
		int owners, conversions;
		bool exists, directory;
		struct stat live;
		enum system_file_kind kind;
		char link_digest[65];

		asset.type = sqlite3_column_int(stmt, 0);
		if (asset.type == ASSET_COMMENT)
			continue;
		directory = asset.type == ASSET_DIR || asset.type == ASSET_DIR_OWNER_MODE;
		if (!directory && asset.type != ASSET_FILE && asset.type != ASSET_FILE_OWNER_MODE &&
		    asset.type != ASSET_CONFIG) {
			SET_ERRORX(MPORT_ERR_FATAL, "Unsupported system asset type in %s", pkg);
			goto done;
		}
		if (data == NULL) {
			SET_ERRORX(MPORT_ERR_FATAL, "Missing system asset path in %s", pkg);
			goto done;
		}
		if (mport_config_path("/", data, path, sizeof(path)) != MPORT_OK)
			goto done;
		if (!mport_starts_with(KERNEL_DIR "/", path) &&
		    !(directory && (strcmp(path, KERNEL_DIR) == 0 || strcmp(path, "/boot") == 0)))
			item->kernel_only = false;
		if (directory) {
			if (check_target_path(mport, path, SYSTEM_DIRECTORY, &live, &exists) !=
			    MPORT_OK)
				goto done;
			if (strcmp(path, EMPTY_DIR) == 0 &&
			    mport_db_do(mport->db,
				"INSERT INTO temp.system_paths SELECT %Q,%Q,%d,NULL,0,0,0 "
				"WHERE NOT EXISTS (SELECT 1 FROM temp.system_paths WHERE path=%Q AND kind=%d)",
				path, pkg, SYSTEM_DIRECTORY, path, SYSTEM_DIRECTORY) != MPORT_OK)
				goto done;
			continue;
		}
		if (mport_bundle_read_next_entry(bundle, &entry) != MPORT_OK)
			goto done;
		if (entry == NULL || strcmp(archive_entry_pathname(entry), data) != 0) {
			SET_ERRORX(MPORT_ERR_FATAL, "Unexpected system payload for %s", path);
			goto done;
		}
		const char *symlink = archive_entry_symlink(entry);
		const char *hardlink = archive_entry_hardlink(entry);
		kind = asset.type == ASSET_CONFIG ? SYSTEM_CONFIG : SYSTEM_REGULAR;
		if (asset.type != ASSET_CONFIG && symlink != NULL && valid_symlink(entry, path)) {
			kind = SYSTEM_SYMLINK;
			mport_system_link_digest(symlink, link_digest);
			digest = link_digest;
		} else if (asset.type != ASSET_CONFIG && hardlink != NULL && symlink == NULL &&
		    archive_entry_size(entry) == 0 && digest != NULL) {
			char target[FILENAME_MAX];
			int earlier;
			if (mport_config_path("/", hardlink, target, sizeof(target)) != MPORT_OK ||
			    mport_db_count(mport->db, &earlier,
				"SELECT COUNT(*) FROM temp.system_paths WHERE path=%Q AND pkg=%Q "
				"AND kind=%d AND digest=%Q",
				target, pkg, SYSTEM_REGULAR, digest) != MPORT_OK)
				goto done;
			if (earlier != 1) {
				SET_ERRORX(MPORT_ERR_FATAL,
				    "Hardlink target must be an earlier file in %s: %s", pkg, path);
				goto done;
			}
			kind = SYSTEM_HARDLINK;
		} else if (symlink != NULL || hardlink != NULL ||
		    archive_entry_filetype(entry) != AE_IFREG) {
			SET_ERRORX(MPORT_ERR_FATAL, "Unexpected system payload for %s", path);
			goto done;
		}
		if (kind == SYSTEM_CONFIG || kind == SYSTEM_SYMLINK)
			item->kernel_only = false;
		if (digest == NULL || strlen(digest) != 64) {
			SET_ERRORX(MPORT_ERR_FATAL, "Missing system payload digest for %s", path);
			goto done;
		}
		if (check_target_path(mport, path, kind, &live, &exists) != MPORT_OK)
			goto done;
		if (mport_db_do(mport->db,
			"INSERT INTO temp.system_paths VALUES (%Q,%Q,%d,%Q,%lld,%lld,%lld)", path,
			pkg, kind, digest, (long long)live.st_dev, (long long)live.st_ino,
			(long long)(S_ISREG(live.st_mode) ? live.st_nlink : 0)) != MPORT_OK) {
			SET_ERRORX(MPORT_ERR_FATAL, "Duplicate system asset path %s", path);
			goto done;
		}
		if (mport_db_count(mport->db, &owners,
			"SELECT COUNT(*) FROM assets WHERE data=%Q AND pkg!=%Q", path,
			pkg) != MPORT_OK ||
		    mport_db_count(mport->db, &conversions,
			"SELECT COUNT(*) FROM assets WHERE data=%Q AND pkg=%Q AND "
			"(type=%d) != %d AND type IN (%d,%d,%d)",
			path, pkg, ASSET_CONFIG, asset.type == ASSET_CONFIG, ASSET_FILE,
			ASSET_FILE_OWNER_MODE, ASSET_CONFIG) != MPORT_OK)
			goto done;
		if (owners != 0 || conversions != 0) {
			SET_ERRORX(MPORT_ERR_FATAL,
			    "Ownership conflict or unplanned asset transition at %s", path);
			goto done;
		}
		if (asset.type == ASSET_CONFIG && item->changed) {
			strlcpy(asset.checksum, digest, sizeof(asset.checksum));
			if (mport_config_install(mport, bundle, entry, pkg, path, &asset, true) !=
			    MPORT_OK)
				goto done;
			continue;
		}
		if (kind != SYSTEM_SYMLINK && kind != SYSTEM_HARDLINK &&
		    verify_payload(bundle, path, digest) != MPORT_OK)
			goto done;
		if (!item->changed) {
			if (mport_db_count(mport->db, &owners,
				"SELECT COUNT(*) FROM assets WHERE data=%Q AND pkg=%Q AND type=%d AND checksum=%Q",
				path, pkg, asset.type, digest) != MPORT_OK)
				goto done;
			if (owners != 1) {
				SET_ERRORX(MPORT_ERR_FATAL,
				    "Published contents changed without a version bump: %s", path);
				goto done;
			}
		} else if (exists) {
			if (mport_db_count(mport->db, &owners,
				"SELECT COUNT(*) FROM assets WHERE data=%Q AND pkg=%Q", path,
				pkg) != MPORT_OK)
				goto done;
			if (owners == 0 && !live_payload_matches(path, kind, digest)) {
				SET_ERRORX(MPORT_ERR_FATAL,
				    "Unmanaged file obstructs system update: %s", path);
				goto done;
			}
		}
	}
	if (rc != SQLITE_DONE) {
		SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		goto done;
	}
	if (mport_bundle_read_next_entry(bundle, &entry) != MPORT_OK)
		goto done;
	if (entry != NULL) {
		SET_ERRORX(MPORT_ERR_FATAL, "Unexpected extra payload in %s", pkg);
		goto done;
	}
	result = MPORT_OK;
	if (preview)
		mport_call_msg_cb(
		    mport, "%s %s-%s", item->changed ? "Plan" : "Keep", pkg, item->pkg->version);

done:
	sqlite3_finalize(stmt);
	return result;
}

static int
inspect_bundle(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ struct system_item *item,
    /*@notnull@*/ const char *release, bool preview)
{
	mportBundleRead *bundle = NULL;
	mportPackageMeta **pkgs = NULL, **old = NULL;
	int result = MPORT_ERR_FATAL;
	const char *name;

	if (open_bundle(mport, item->fd, &bundle) != MPORT_OK ||
	    mport_pkgmeta_read_stub(mport, &pkgs) != MPORT_OK)
		goto done;
	if (pkgs == NULL || pkgs[0] == NULL || pkgs[1] != NULL ||
	    pkgs[0]->type != MPORT_TYPE_SYSTEM || !valid_name(pkgs[0]->name) ||
	    strcmp(pkgs[0]->prefix, "/") != 0 || strcmp(pkgs[0]->os_release, release) != 0) {
		SET_ERROR(MPORT_ERR_FATAL,
		    "Expected one system package for the target release and prefix /");
		goto done;
	}
	name = pkgs[0]->name;
	if (mport_check_mutation_type(mport, pkgs[0]) != MPORT_OK ||
	    mport_pkgmeta_search_master(mport, &old, "pkg=%Q", name) != MPORT_OK)
		goto done;
	item->installed = old != NULL && old[0] != NULL;
	item->changed = !item->installed;
	if (item->installed) {
		int cmp = mport_version_cmp(pkgs[0]->version, old[0]->version);
		if (cmp < 0 || strcmp(old[0]->os_release, release) != 0 ||
		    (cmp > 0 && mport_lock_islocked(old[0]) == MPORT_LOCKED)) {
			SET_ERRORX(
			    MPORT_ERR_FATAL, "System package is locked or incompatible: %s", name);
			goto done;
		}
		item->changed = cmp > 0;
	}

	if (mport_db_do(mport->db, "INSERT INTO temp.system_packages VALUES (%Q,%Q)", name,
		pkgs[0]->version) != MPORT_OK ||
	    mport_db_do(mport->db,
		"INSERT INTO temp.system_dependencies "
		"SELECT pkg,depend_pkgname,depend_pkgversion FROM stub.depends WHERE pkg=%Q",
		name) != MPORT_OK ||
	    mport_db_do(mport->db,
		"INSERT INTO temp.system_conflicts "
		"SELECT pkg,conflict_pkg,conflict_version FROM stub.conflicts WHERE pkg=%Q",
		name) != MPORT_OK)
		goto done;
	item->pkg = pkgs[0];
	pkgs[0] = NULL;
	result = inspect_assets(mport, bundle, item, preview);

done:
	mport_pkgmeta_vec_free(pkgs);
	mport_pkgmeta_vec_free(old);
	if (bundle != NULL && mport_bundle_read_finish(mport, bundle) != MPORT_OK)
		result = MPORT_ERR_FATAL;
	return result;
}

static int
check_plan(/*@notnull@*/ mportInstance *mport)
{
	sqlite3_stmt *stmt = NULL;
	int count, rc;

	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM packages p WHERE type=%d AND "
		"(status!='clean' OR pkg NOT IN (SELECT pkg FROM temp.system_packages))",
		MPORT_TYPE_SYSTEM) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count != 0)
		RETURN_ERROR(MPORT_ERR_FATAL,
		    "Catalog omits an installed system package or its registry is incomplete");
	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM temp.system_conflicts c JOIN "
		"(SELECT pkg,version FROM temp.system_packages UNION ALL "
		"SELECT pkg,version FROM packages WHERE type=%d) p "
		"ON p.pkg GLOB c.name AND p.version GLOB c.version WHERE p.pkg!=c.pkg",
		MPORT_TYPE_APP) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count != 0)
		RETURN_ERROR(MPORT_ERR_FATAL, "The system catalog contains conflicting packages");

	/* Clearing inode flags affects every hardlink, including old aliases. */
	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM (SELECT dev,ino FROM temp.system_paths WHERE nlink>1 "
		"GROUP BY dev,ino HAVING COUNT(*) != MAX(nlink) OR COUNT(DISTINCT pkg)!=1)") !=
	    MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count != 0)
		RETURN_ERROR(
		    MPORT_ERR_FATAL, "System update cannot replace an incomplete hardlink group");

	/* Order in the signed catalog is the installation order. */
	if (mport_db_prepare(mport->db, &stmt,
		"SELECT d.pkg,d.name,d.version,b.version FROM temp.system_dependencies d "
		"JOIN temp.system_packages a ON a.pkg=d.pkg "
		"LEFT JOIN temp.system_packages b ON b.pkg=d.name AND b.rowid<a.rowid") != MPORT_OK)
		RETURN_CURRENT_ERROR;
	while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
		const char *required = (const char *)sqlite3_column_text(stmt, 2);
		const char *version = (const char *)sqlite3_column_text(stmt, 3);
		if (version == NULL ||
		    (required != NULL && mport_version_require_check(version, required) != 0)) {
			SET_ERRORX(MPORT_ERR_FATAL,
			    "%s needs a compatible %s earlier in the system catalog",
			    sqlite3_column_text(stmt, 0), sqlite3_column_text(stmt, 1));
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		}
	}
	sqlite3_finalize(stmt);
	if (rc != SQLITE_DONE)
		RETURN_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
	return MPORT_OK;
}

static int
apply_item(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ struct system_item *item)
{
	mportBundleRead *bundle = NULL;
	int result;
	mportPackageMeta *pkg = item->pkg;

	if (!item->changed)
		return MPORT_OK;
	mport_call_msg_cb(
	    mport, "%s %s-%s", item->installed ? "Update" : "Install", pkg->name, pkg->version);
	pkg->install_date = mport_get_time();
	pkg->automatic = MPORT_EXPLICIT;
	pkg->action = MPORT_ACTION_INSTALL;
	result = open_bundle(mport, item->fd, &bundle);
	if (result == MPORT_OK) {
		result = item->installed ? mport_bundle_read_update_pkg(mport, bundle, pkg) :
					   mport_bundle_read_install_pkg(mport, bundle, pkg, NULL);
	}
	if (bundle != NULL && mport_bundle_read_finish(mport, bundle) != MPORT_OK)
		result = MPORT_ERR_FATAL;
	return result;
}

static int
start_command(/*@notnull@*/ char *const argv[],
    /*@null@*/ const posix_spawn_file_actions_t *actions, /*@out@*/ pid_t *pid)
{
	char *const environment[] = { "PATH=/sbin:/bin:/usr/sbin:/usr/bin", "LC_ALL=C", NULL };
	int error;

	error = posix_spawn(pid, argv[0], actions, NULL, argv, environment);
	if (error != 0)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot run %s: %s", argv[0], strerror(error));
	return MPORT_OK;
}

static int
wait_command(pid_t pid, /*@notnull@*/ const char *description)
{
	int status;

	while (waitpid(pid, &status, 0) == -1) {
		if (errno != EINTR)
			RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot wait for %s: %s", description,
			    strerror(errno));
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s failed", description);
	return MPORT_OK;
}

static int
run_command(/*@notnull@*/ char *const argv[])
{
	pid_t pid;

	if (start_command(argv, NULL, &pid) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	return wait_command(pid, argv[0]);
}

/* On success a declared /var/empty is empty, root-owned, and system immutable. */
static int
protect_empty_directory(/*@notnull@*/ /*@observer@*/ /*@in@*/ const mportInstance *mport)
/*@requires mport->rootfd >= 0 @*/
{
	struct stat root, st;
	/*@observer@*/ /*@null@*/ struct dirent *entry;
	/*@only@*/ /*@null@*/ DIR *dir;
	int fd, parent, count, error;

	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM temp.system_paths WHERE path=%Q AND kind=%d", EMPTY_DIR,
		SYSTEM_DIRECTORY) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count == 0)
		return MPORT_OK;
	parent = openat(mport->rootfd, "var", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (parent == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot open /var: %s", strerror(errno));
	fd = openat(parent, "empty", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	error = errno;
	close(parent);
	if (fd == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot open %s: %s", EMPTY_DIR, strerror(error));
	if (fstat(mport->rootfd, &root) == -1 || fstat(fd, &st) == -1 || st.st_dev != root.st_dev ||
	    st.st_uid != 0 || st.st_gid != 0 || (st.st_mode & ALLPERMS) != 0555) {
		close(fd);
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unexpected metadata for %s", EMPTY_DIR);
	}
	dir = fdopendir(fd);
	if (dir == NULL) {
		error = errno;
		close(fd);
		RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot read %s: %s", EMPTY_DIR, strerror(error));
	}
	/* Preserve local flags and seal the empty directory used for privilege separation. */
	errno = 0;
	while ((entry = readdir(dir)) != NULL) {
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
			closedir(dir);
			RETURN_ERRORX(MPORT_ERR_FATAL, "%s contains unexpected files", EMPTY_DIR);
		}
	}
	error = errno;
	if (error == 0 && (st.st_flags & SF_IMMUTABLE) == 0 &&
	    fchflags(fd, st.st_flags | SF_IMMUTABLE) == -1)
		error = errno;
	closedir(dir);
	if (error != 0)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot protect %s: %s", EMPTY_DIR, strerror(error));
	return MPORT_OK;
}

static int
finalize_system(/*@notnull@*/ mportInstance *mport)
{
	int count;

	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM config_files WHERE candidate IS NOT NULL") != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count != 0) {
		if (mport_setting_set(mport, UPDATE_STATE, "pending") != MPORT_OK)
			RETURN_CURRENT_ERROR;
		RETURN_ERROR(MPORT_ERR_FATAL,
		    "System update has unresolved configuration; review before booting");
	}

	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM temp.system_paths WHERE path='/etc/master.passwd' OR path='/etc/group'") !=
	    MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count != 0) {
		char *const args[] = { "/usr/sbin/pwd_mkdb", "-p", "-d", "/etc",
			"/etc/master.passwd", NULL };
		if (run_command(args) != MPORT_OK)
			RETURN_CURRENT_ERROR;
		const struct passwd *root = getpwnam("root");
		const struct group *wheel = getgrnam("wheel");
		if (root == NULL || root->pw_uid != 0 || wheel == NULL || wheel->gr_gid != 0)
			RETURN_ERROR(
			    MPORT_ERR_FATAL, "Missing required root account or wheel group");
	}
	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM temp.system_paths WHERE path='/etc/services'") != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count != 0) {
		char *const args[] = { "/usr/sbin/services_mkdb", "-q", "-o", "/var/db/services.db",
			"/etc/services", NULL };
		if (run_command(args) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}
	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM temp.system_paths WHERE path GLOB '/boot/kernel/*'") !=
	    MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count != 0) {
		char *const args[] = { "/usr/sbin/kldxref", "/boot/kernel", NULL };
		if (run_command(args) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}
	if (protect_empty_directory(mport) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	return mport_setting_set(mport, UPDATE_STATE, "ready");
}

static void
free_system_items(/*@notnull@*/ struct system_item items[], size_t n)
{
	for (size_t i = 0; i < n; i++) {
		close(items[i].fd);
		mport_pkgmeta_free(items[i].pkg);
	}
}

static int
prepare_system_catalog(/*@notnull@*/ const char *catalog, /*@notnull@*/ const char *signature,
    /*@notnull@*/ const char *key, int cache, /*@notnull@*/ struct system_item items[],
    /*@out@*/ size_t *n)
{
	/*@only@*/ char *contents = NULL, *parent = NULL, *cursor, *line;
	struct utsname host;
	char expected[sizeof(host.release) + 64];
	int repo = -1, result = MPORT_ERR_FATAL;

	*n = 0;
	if (uname(&host) == -1)
		RETURN_ERROR(MPORT_ERR_FATAL, strerror(errno));
	int printed = snprintf(
	    expected, sizeof(expected), "MPORT-SYSTEM-1 %s %s", host.release, host.machine);
	if (printed < 0 || (size_t)printed >= sizeof(expected))
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid system catalog target");
	if (verify_catalog(catalog, signature, key, cache, &contents) != MPORT_OK)
		goto done;
	cursor = contents;
	line = strsep(&cursor, "\n");
	if (line == NULL || strcmp(line, expected) != 0) {
		SET_ERRORX(MPORT_ERR_FATAL, "Wrong system catalog target, expected %s", expected);
		goto done;
	}
	parent = mport_directory(catalog);
	repo = open(parent != NULL && *parent != '\0' ? parent : ".",
	    O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (repo == -1) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Cannot open system bundle directory: %s", strerror(errno));
		goto done;
	}
	while ((line = strsep(&cursor, "\n")) != NULL && *line != '\0') {
		char *name = strchr(line, ' ');
		if (*n == PACKAGE_LIMIT || name == NULL || name - line != 64 ||
		    strspn(line, "0123456789abcdef") != 64 || !valid_name(name + 1) ||
		    strrchr(name + 1, '.') == NULL ||
		    strcmp(strrchr(name + 1, '.'), ".mport") != 0) {
			SET_ERROR(MPORT_ERR_FATAL, "Invalid bundle entry in system catalog");
			goto done;
		}
		*name++ = '\0';
		if (stage_bundle(repo, cache, name, line, &items[*n].fd) != MPORT_OK)
			goto done;
		++*n;
	}
	if (*n == 0 || cursor != NULL) {
		SET_ERROR(MPORT_ERR_FATAL, "Empty or malformed system catalog");
		goto done;
	}
	result = MPORT_OK;

done:
	if (repo != -1)
		close(repo);
	free(parent);
	free(contents);
	return result;
}

struct ufs_update {
	/*@observer@*/ const char *token;
	bool stage_kernel;
	bool trial_scheduled;
};

/* The loader receives the unique transaction token only on the trial boot. */
static int
check_ufs_kernel(/*@notnull@*/ const struct ufs_update *ufs, /*@notnull@*/ const char *digest)
{
	const char *token = ufs->token;
	char expected[sizeof(UFS_TRIAL) + UFS_TOKEN_LENGTH + sizeof("/kernel")];
	char running[PATH_MAX], loaded_token[UFS_TOKEN_LENGTH + 2];
	size_t len = sizeof(running);

	(void)snprintf(expected, sizeof(expected), "%s%s/kernel", UFS_TRIAL, token);
	if (sysctlbyname("kern.bootfile", running, &len, NULL, 0) == -1 ||
	    strcmp(running, expected) != 0 ||
	    kenv(KENV_GET, UFS_TOKEN, loaded_token, sizeof(loaded_token)) != UFS_TOKEN_LENGTH + 1 ||
	    strcmp(loaded_token, token) != 0)
		RETURN_ERROR(MPORT_ERR_FATAL,
		    "Reboot into the staged system kernel before updating userland");
	if (!live_payload_matches(expected, SYSTEM_REGULAR, digest))
		RETURN_ERROR(
		    MPORT_ERR_FATAL, "The trial kernel no longer matches the signed system update");
	return MPORT_OK;
}

static int
sync_kernel_tree(/*@notnull@*/ char *path)
{
	char *paths[] = { path, NULL };
	FTS *tree = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR | FTS_XDEV, NULL);
	FTSENT *ent;
	int error = 0;

	if (tree == NULL)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot inspect kernel directory %s: %s", path,
		    strerror(errno));
	for (;;) {
		errno = 0;
		ent = fts_read(tree);
		if (ent == NULL) {
			error = errno;
			break;
		}
		if (ent->fts_info == FTS_ERR || ent->fts_info == FTS_DNR ||
		    ent->fts_info == FTS_NS) {
			error = ent->fts_errno;
			break;
		}
		if (ent->fts_info != FTS_F && ent->fts_info != FTS_DP)
			continue;
		int fd = open(ent->fts_accpath, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
		if (fd == -1 || fsync(fd) == -1)
			error = errno;
		if (fd != -1)
			close(fd);
		if (error != 0)
			break;
	}
	if (fts_close(tree) == -1 && error == 0)
		error = errno;
	if (error != 0)
		RETURN_ERRORX(
		    MPORT_ERR_FATAL, "Cannot sync kernel directory %s: %s", path, strerror(error));
	return MPORT_OK;
}

static int
install_trial_kernel(/*@notnull@*/ const char *root, /*@notnull@*/ struct system_item *kernel,
    mportVerbosity verbosity)
{
	(void)fflush(NULL);
	pid_t pid = fork();
	if (pid == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot start kernel staging: %s", strerror(errno));
	if (pid != 0)
		return wait_command(pid, "Kernel staging");

	if (chdir(root) == -1 || chroot(".") == -1 || chdir("/") == -1 ||
	    mkdir("/tmp", 0700) == -1 || mkdir("/var", 0755) == -1 ||
	    mkdir("/var/db", 0755) == -1 || mkdir("/boot", 0755) == -1 ||
	    mkdir(KERNEL_DIR, 0755) == -1) {
		warn("Cannot prepare kernel staging root");
		_exit(EXIT_FAILURE);
	}
	/*@only@*/ mportInstance *target = mport_instance_new();
	if (target == NULL)
		_exit(EXIT_FAILURE);
	int result = mport_instance_init(target, NULL, NULL, true, verbosity);
	target->systemTransaction = true;
	kernel->installed = false;
	if (result == MPORT_OK)
		result = apply_item(target, kernel);
	if (result != MPORT_OK)
		warnx("%s", mport_err_string());
	int closed = mport_instance_free(target);
	(void)fflush(NULL);
	_exit(result == MPORT_OK && closed == MPORT_OK ? EXIT_SUCCESS : EXIT_FAILURE);
}

static int
check_nextboot(void)
{
	static const char disabled[] = "nextboot_enable=\"NO\"";
	char line[sizeof(disabled)];
	int fd = open("/boot/nextboot.conf", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	if (fd == -1 && errno == ENOENT)
		return MPORT_OK;
	if (fd == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot inspect nextboot.conf: %s", strerror(errno));
	struct stat st;
	ssize_t n =
	    fstat(fd, &st) == 0 && S_ISREG(st.st_mode) ? read(fd, line, sizeof(disabled) - 1) : -1;
	close(fd);
	if (n != sizeof(disabled) - 1 || memcmp(line, disabled, sizeof(disabled) - 1) != 0)
		RETURN_ERROR(MPORT_ERR_FATAL, "A nextboot configuration is already pending");
	return MPORT_OK;
}

static int
stage_ufs_kernel(/*@notnull@*/ struct system_item *kernel,
    /*@notnull@*/ struct ufs_update *ufs, mportVerbosity verbosity)
{
	const char *token = ufs->token;
	char scratch[] = "/boot/.mport-ufs.XXXXXXXX";
	char installed[sizeof(scratch) + sizeof(KERNEL_DIR)];
	char backup[sizeof(scratch) + sizeof("/fallback")];
	char trial[sizeof(UFS_TRIAL) + UFS_TOKEN_LENGTH],
	    previous[sizeof(KERNEL_OLD ".") + UFS_TOKEN_LENGTH];
	char env[sizeof(UFS_TOKEN "=") + UFS_TOKEN_LENGTH];
	char bootfile[PATH_MAX];
	size_t len = sizeof(bootfile);
	char *const copy[] = { "/bin/cp", "-a", KERNEL_DIR, backup, NULL };
	char *const hints[] = { "/usr/sbin/kldxref", installed, NULL };
	char *const next[] = { "/sbin/nextboot", "-k", trial + sizeof("/boot/") - 1, "-e", env,
		NULL };
	struct stat st;
	int result = MPORT_ERR_FATAL;

	if (sysctlbyname("kern.bootfile", bootfile, &len, NULL, 0) == -1 ||
	    strcmp(bootfile, KERNEL_DIR "/kernel") != 0)
		RETURN_ERROR(
		    MPORT_ERR_FATAL, "Boot the default kernel before staging a UFS update");
	if (check_nextboot() != MPORT_OK)
		RETURN_CURRENT_ERROR;
	int boot = open("/boot", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (boot == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot open /boot: %s", strerror(errno));
	if (mkdtemp(scratch) == NULL) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Cannot create kernel staging root: %s", strerror(errno));
		goto done;
	}
	(void)snprintf(installed, sizeof(installed), "%s%s", scratch, KERNEL_DIR);
	(void)snprintf(backup, sizeof(backup), "%s/fallback", scratch);
	(void)snprintf(trial, sizeof(trial), "%s%s", UFS_TRIAL, token);
	(void)snprintf(previous, sizeof(previous), "%s.%s", KERNEL_OLD, token);
	(void)snprintf(env, sizeof(env), "%s=%s", UFS_TOKEN, token);

	if (install_trial_kernel(scratch, kernel, verbosity) != MPORT_OK ||
	    run_command(hints) != MPORT_OK || run_command(copy) != MPORT_OK ||
	    sync_kernel_tree(installed) != MPORT_OK || sync_kernel_tree(backup) != MPORT_OK)
		goto cleanup;
	if (lstat(KERNEL_OLD, &st) == 0) {
		if (!S_ISDIR(st.st_mode) || rename(KERNEL_OLD, previous) == -1) {
			SET_ERROR(
			    MPORT_ERR_FATAL, "Cannot preserve the existing kernel.old directory");
			goto cleanup;
		}
	} else if (errno != ENOENT) {
		SET_ERRORX(MPORT_ERR_FATAL, "Cannot inspect kernel.old: %s", strerror(errno));
		goto cleanup;
	}
	if (rename(backup, KERNEL_OLD) == -1 || rename(installed, trial) == -1 ||
	    fsync(boot) == -1) {
		SET_ERRORX(MPORT_ERR_FATAL, "Cannot publish trial and fallback kernels: %s",
		    strerror(errno));
		goto cleanup;
	}
	if (check_nextboot() != MPORT_OK || run_command(next) != MPORT_OK)
		goto cleanup;
	ufs->trial_scheduled = true;
	if (fsync(boot) == -1) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Cannot sync the scheduled kernel trial: %s", strerror(errno));
		goto cleanup;
	}
	result = MPORT_OK;

cleanup:
	if (mport_rmtree(scratch) != MPORT_OK)
		warnx("Kernel staging files remain under %s", scratch);
done:
	close(boot);
	return result;
}

static int
check_ufs_plan(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ struct system_item items[],
    size_t n, /*@notnull@*/ struct ufs_update *ufs)
{
	sqlite3_stmt *stmt = NULL;
	if (mport_db_prepare(mport->db, &stmt,
		"SELECT pkg,digest FROM temp.system_paths WHERE path=%Q AND kind=%d",
		KERNEL_DIR "/kernel", SYSTEM_REGULAR) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (sqlite3_step(stmt) != SQLITE_ROW) {
		sqlite3_finalize(stmt);
		RETURN_ERROR(MPORT_ERR_FATAL, "The catalog must contain a complete kernel package");
	}
	char name[NAME_MAX + 1], digest[65];
	strlcpy(name, (const char *)sqlite3_column_text(stmt, 0), sizeof(name));
	strlcpy(digest, (const char *)sqlite3_column_text(stmt, 1), sizeof(digest));
	sqlite3_finalize(stmt);
	int count;
	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM temp.system_paths WHERE path GLOB '/boot/kernel/*' AND pkg!=%Q",
		name) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count != 0)
		RETURN_ERROR(MPORT_ERR_FATAL,
		    "The UFS trial requires one package for the kernel and its modules");
	for (size_t i = 0; i < n; i++) {
		struct system_item *kernel = &items[i];
		if (strcmp(kernel->pkg->name, name) != 0)
			continue;
		if (!kernel->kernel_only || !kernel->installed)
			RETURN_ERROR(MPORT_ERR_FATAL,
			    "The UFS trial requires an installed kernel-only package");
		if (!ufs->stage_kernel)
			return check_ufs_kernel(ufs, digest);
		if (!kernel->changed ||
		    live_payload_matches(KERNEL_DIR "/kernel", SYSTEM_REGULAR, digest))
			RETURN_ERROR(MPORT_ERR_FATAL, "The UFS trial requires a new kernel build");
		return stage_ufs_kernel(kernel, ufs, mport->verbosity);
	}
	RETURN_ERROR(MPORT_ERR_FATAL, "Cannot find the signed kernel package");
}

static int
apply_system_catalog(/*@notnull@*/ mportInstance *mport,
    /*@notnull@*/ struct system_item items[], size_t n, bool dry_run, bool bootstrap,
    /*@null@*/ struct ufs_update *ufs)
{
	/*@only@*/ char *state = NULL;
	struct utsname host;
	struct stat root, dbdir;
	int lock = -1, installed, result = MPORT_ERR_FATAL;
	bool context = mport->systemTransaction;

	if (uname(&host) == -1)
		RETURN_ERROR(MPORT_ERR_FATAL, strerror(errno));
	if (ufs == NULL) {
		lock = open(MPORT_INST_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (lock == -1 || flock(lock, LOCK_EX | LOCK_NB) == -1 ||
		    fstat(mport->rootfd, &root) == -1 || fstat(lock, &dbdir) == -1 ||
		    dbdir.st_dev != root.st_dev) {
			SET_ERROR(MPORT_ERR_FATAL,
			    "System updater could not lock a registry on the target filesystem");
			goto done;
		}
	}
	state = mport_setting_get(mport, UPDATE_STATE);
	if (state != NULL && strcmp(state, "applying") == 0) {
		SET_ERROR(MPORT_ERR_FATAL,
		    ufs != NULL ?
			"Interrupted UFS userland update; restore the root and package registry from backup" :
			"Interrupted system update; restore or discard this candidate root");
		goto done;
	}
	if (mport_db_count(mport->db, &installed, "SELECT COUNT(*) FROM packages WHERE type=%d",
		MPORT_TYPE_SYSTEM) != MPORT_OK)
		goto done;
	if (state != NULL && strcmp(state, "pending") == 0) {
		int pending;
		if (mport_db_count(mport->db, &pending,
			"SELECT COUNT(*) FROM config_files WHERE candidate IS NOT NULL") !=
		    MPORT_OK)
			goto done;
		if (pending != 0) {
			SET_ERROR(
			    MPORT_ERR_FATAL, "Resolve pending configuration before continuing");
			goto done;
		}
	}
	if (bootstrap != (installed == 0)) {
		SET_ERROR(MPORT_ERR_FATAL,
		    "Use --bootstrap only for a target with no registered system packages");
		goto done;
	}

	if (mport_db_do(mport->db,
		"CREATE TEMP TABLE system_packages (pkg TEXT PRIMARY KEY, version TEXT)") !=
		MPORT_OK ||
	    mport_db_do(mport->db,
		"CREATE TEMP TABLE system_paths (path TEXT PRIMARY KEY, pkg TEXT, "
		"kind INTEGER, digest TEXT, dev INTEGER, ino INTEGER, nlink INTEGER)") !=
		MPORT_OK ||
	    mport_db_do(mport->db,
		"CREATE TEMP TABLE system_dependencies (pkg TEXT, name TEXT, version TEXT)") !=
		MPORT_OK ||
	    mport_db_do(mport->db,
		"CREATE TEMP TABLE system_conflicts (pkg TEXT, name TEXT, version TEXT)") !=
		MPORT_OK)
		goto done;
	mport->systemTransaction = true;
	for (size_t i = 0; i < n; i++) {
		if (inspect_bundle(mport, &items[i], host.release, dry_run) != MPORT_OK)
			goto done;
	}
	if (check_plan(mport) != MPORT_OK)
		goto done;
	if (ufs != NULL) {
		result = check_ufs_plan(mport, items, n, ufs);
		if (result != MPORT_OK || ufs->stage_kernel)
			goto done;
		result = MPORT_ERR_FATAL;
	}
	if (dry_run) {
		result = MPORT_OK;
		goto done;
	}

	if (mport_setting_set(mport, UPDATE_STATE, "applying") != MPORT_OK)
		goto done;
	for (size_t i = 0; i < n; i++) {
		if (apply_item(mport, &items[i]) != MPORT_OK)
			goto done;
	}
	result = finalize_system(mport);
	if (result == MPORT_OK)
		mport_call_msg_cb(mport, "System update validated in the target root.");

done:
	mport->systemTransaction = context;
	if (lock != -1)
		close(lock);
	free(state);
	return result;
}

int
mport_system_upgrade(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *catalog,
    /*@notnull@*/ const char *signature, /*@notnull@*/ const char *key, bool dry_run,
    bool bootstrap)
{
	struct system_item items[PACKAGE_LIMIT] = { 0 };
	size_t n;
	int result;

	if (*mport->root != '\0')
		RETURN_ERROR(MPORT_ERR_FATAL, "The system updater must run inside the target root");
	result = prepare_system_catalog(catalog, signature, key, -1, items, &n);
	if (result == MPORT_OK)
		result = apply_system_catalog(mport, items, n, dry_run, bootstrap, NULL);
	free_system_items(items, n);
	return result;
}

/* Compare the registry and its persistent journals without opening SQLite in the live root. */
struct registry_snapshot {
	struct stat files[3];
	bool present[3];
};

static int
snapshot_registry(int fd, /*@out@*/ struct registry_snapshot *snapshot)
{
	const char *const names[] = { "master.db", "master.db-wal", "master.db-journal" };
	struct stat locked, current;

	if (fstat(fd, &locked) == -1 || lstat(MPORT_INST_DIR, &current) == -1 ||
	    locked.st_dev != current.st_dev || locked.st_ino != current.st_ino)
		RETURN_ERROR(MPORT_ERR_FATAL, "The live package registry directory changed");
	for (size_t i = 0; i < nitems(names); i++) {
		struct stat *st = &snapshot->files[i];

		snapshot->present[i] = fstatat(fd, names[i], st, AT_SYMLINK_NOFOLLOW) == 0;
		if (!snapshot->present[i] && i != 0 && errno == ENOENT)
			continue;
		if (!snapshot->present[i] || !S_ISREG(st->st_mode))
			RETURN_ERRORX(
			    MPORT_ERR_FATAL, "Cannot inspect live registry file %s", names[i]);
	}
	return MPORT_OK;
}

static bool
same_registry(/*@notnull@*/ const struct registry_snapshot *before,
    /*@notnull@*/ const struct registry_snapshot *after)
{
	for (size_t i = 0; i < nitems(before->files); i++) {
		const struct stat *a = &before->files[i], *b = &after->files[i];

		if (before->present[i] != after->present[i])
			return false;
		if (before->present[i] &&
		    (a->st_dev != b->st_dev || a->st_ino != b->st_ino || a->st_size != b->st_size ||
			a->st_mtim.tv_sec != b->st_mtim.tv_sec ||
			a->st_mtim.tv_nsec != b->st_mtim.tv_nsec ||
			a->st_ctim.tv_sec != b->st_ctim.tv_sec ||
			a->st_ctim.tv_nsec != b->st_ctim.tv_nsec))
			return false;
	}
	return true;
}

static int
check_live_mounts(/*@notnull@*/ const struct statfs *root)
{
	struct statfs *mounts;
	int count = getmntinfo(&mounts, MNT_NOWAIT);
	bool found = false;

	for (int i = 0; i < count; i++) {
		const struct statfs *mount = &mounts[i];
		if (strcmp(mount->f_mntonname, "/") == 0 &&
		    strcmp(mount->f_mntfromname, root->f_mntfromname) == 0)
			found = true;
		else if (strcmp(mount->f_mntonname, "/dev") != 0 ||
		    strcmp(mount->f_fstypename, "devfs") != 0)
			RETURN_ERRORX(MPORT_ERR_FATAL,
			    "System updates require a single %s root filesystem; found %s",
			    root->f_fstypename, mount->f_mntonname);
	}
	if (!found)
		RETURN_ERROR(MPORT_ERR_FATAL, "Cannot confirm the live root mount");
	return MPORT_OK;
}

static int
lock_ufs_registry(/*@notnull@*/ mportInstance *mport)
{
	struct statfs fs;
	struct stat root, dbdir;
	int jailed;
	size_t len = sizeof(jailed);

	if (geteuid() != 0 || sysctlbyname("security.jail.jailed", &jailed, &len, NULL, 0) == -1 ||
	    jailed || *mport->root != '\0') {
		SET_ERROR(MPORT_ERR_FATAL, "UFS system updates require root on the host");
		return -1;
	}
	if (fstatfs(mport->rootfd, &fs) == -1 || strcmp(fs.f_fstypename, "ufs") != 0) {
		SET_ERROR(MPORT_ERR_FATAL, "UFS system updates require a UFS root");
		return -1;
	}
	if (check_live_mounts(&fs) != MPORT_OK || mport_require_writable(mport) != MPORT_OK)
		return -1;
	int fd = open(MPORT_INST_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd == -1 || flock(fd, LOCK_EX | LOCK_NB) == -1 || fstat(mport->rootfd, &root) == -1 ||
	    fstat(fd, &dbdir) == -1 || root.st_dev != dbdir.st_dev) {
		if (fd != -1)
			close(fd);
		SET_ERROR(MPORT_ERR_FATAL, "Cannot lock the package registry on the UFS root");
		return -1;
	}
	return fd;
}

static int
open_ufs_stage(int registry)
{
	struct stat dir, dbdir;
	int fd = openat(registry, "system-ufs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);

	if (fd == -1) {
		SET_ERROR(MPORT_ERR_FATAL, "No readable staged UFS system update");
		return -1;
	}
	if (fstat(fd, &dir) == -1 || fstat(registry, &dbdir) == -1 || dir.st_dev != dbdir.st_dev ||
	    dir.st_uid != 0 || (dir.st_mode & ALLPERMS) != 0700) {
		close(fd);
		SET_ERROR(
		    MPORT_ERR_FATAL, "Invalid permissions or filesystem for the UFS update stage");
		return -1;
	}
	return fd;
}

static int
stage_token(int cache, /*@out@*/ char *token, bool create)
{
	struct stat st;
	int fd;
	bool ok;

	if (create) {
		static const char digits[] = "0123456789abcdef";
		unsigned char random[UFS_TOKEN_BYTES];
		arc4random_buf(random, sizeof(random));
		for (size_t i = 0; i < sizeof(random); i++) {
			token[2 * i] = digits[random[i] >> 4];
			token[2 * i + 1] = digits[random[i] & 0xf];
		}
		fd = openat(cache, "token", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (fd == -1)
			RETURN_ERROR(MPORT_ERR_FATAL, "Cannot create the UFS trial token");
		ok = write(fd, token, UFS_TOKEN_LENGTH) == UFS_TOKEN_LENGTH && fsync(fd) == 0;
	} else {
		fd = openat(cache, "token", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
		if (fd == -1)
			RETURN_ERROR(MPORT_ERR_FATAL, "The staged UFS update has no trial token");
		ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == UFS_TOKEN_LENGTH &&
		    read(fd, token, UFS_TOKEN_LENGTH) == UFS_TOKEN_LENGTH;
	}
	close(fd);
	token[UFS_TOKEN_LENGTH] = '\0';
	if (!ok || strspn(token, "0123456789abcdef") != UFS_TOKEN_LENGTH)
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid UFS trial token");
	return MPORT_OK;
}

int
mport_system_upgrade_ufs(/*@notnull@*/ mportInstance *mport, /*@null@*/ const char *catalog,
    /*@null@*/ const char *signature, /*@null@*/ const char *key)
{
	struct system_item items[PACKAGE_LIMIT] = { 0 };
	char token[UFS_TOKEN_LENGTH + 1];
	struct ufs_update ufs = { .token = token, .stage_kernel = catalog != NULL };
	bool created = false;
	size_t n = 0;
	int lock = lock_ufs_registry(mport), cache = -1, result = MPORT_ERR_FATAL;

	if (lock == -1)
		RETURN_CURRENT_ERROR;
	if (ufs.stage_kernel) {
		if (signature == NULL || key == NULL) {
			SET_ERROR(
			    MPORT_ERR_FATAL, "A catalog signature and public key are required");
			goto done;
		}
		if (mkdirat(lock, "system-ufs", 0700) == -1) {
			SET_ERRORX(MPORT_ERR_FATAL, "Cannot start a new UFS update at %s: %s",
			    UFS_STAGE, strerror(errno));
			goto done;
		}
		created = true;
	} else {
		catalog = UFS_STAGE "/catalog";
		signature = UFS_STAGE "/catalog.sig";
		key = UFS_STAGE "/key.pem";
	}
	cache = open_ufs_stage(lock);
	if (cache == -1 || stage_token(cache, token, ufs.stage_kernel) != MPORT_OK ||
	    prepare_system_catalog(
		catalog, signature, key, ufs.stage_kernel ? cache : -1, items, &n) != MPORT_OK)
		goto done;
	if (ufs.stage_kernel && (fsync(cache) == -1 || fsync(lock) == -1)) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Cannot sync the staged UFS update: %s", strerror(errno));
		goto done;
	}
	result = apply_system_catalog(mport, items, n, false, false, &ufs);
	if (result == MPORT_OK && ufs.stage_kernel)
		mport_call_msg_cb(mport,
		    "Kernel trial scheduled. Reboot, then run /rescue/mport system-upgrade --ufs-world.");

done:
	if (cache != -1)
		close(cache);
	if ((created && result != MPORT_OK && !ufs.trial_scheduled) ||
	    (!ufs.stage_kernel && result == MPORT_OK)) {
		char message[MPORT_ERROR_MESSAGE_MAX];
		strlcpy(message, mport_err_string(), sizeof(message));
		if (mport_rmtree(UFS_STAGE) != MPORT_OK)
			warnx("Staged system update files remain under %s", UFS_STAGE);
		if (result != MPORT_OK)
			mport_set_err(result, message);
	}
	free_system_items(items, n);
	close(lock);
	return result;
}

int
mport_system_upgrade_ufs_resolve(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *path)
{
	int lock = lock_ufs_registry(mport);
	if (lock == -1)
		RETURN_CURRENT_ERROR;
	int cache = open_ufs_stage(lock);
	int result = MPORT_ERR_FATAL;
	if (cache != -1) {
		/*@only@*/ char *state = mport_setting_get(mport, UPDATE_STATE);
		if (state != NULL && strcmp(state, "pending") == 0)
			result = mport_config_resolve(mport, path);
		else
			result =
			    SET_ERROR(MPORT_ERR_FATAL, "No UFS configuration conflicts to resolve");
		free(state);
		close(cache);
	}
	close(lock);
	return result;
}

static int
check_boot_environments(
    /*@notnull@*/ const char *current, /*@notnull@*/ const char *candidate, bool created)
{
	char *const args[] = { BECTL, "list", "-H", NULL };
	posix_spawn_file_actions_t actions;
	/*@only@*/ char *line = NULL;
	size_t capacity = 0;
	int pipes[2], error, result = MPORT_ERR_FATAL;
	pid_t pid;
	bool current_ok = false, candidate_found = false, candidate_ok = false, valid = true;
	/*@only@*/ FILE *stream;

	if (pipe2(pipes, O_CLOEXEC) == -1)
		RETURN_ERRORX(
		    MPORT_ERR_FATAL, "Cannot read boot environment list: %s", strerror(errno));
	stream = fdopen(pipes[0], "r");
	if (stream == NULL) {
		error = errno;
		close(pipes[0]);
		close(pipes[1]);
		RETURN_ERRORX(
		    MPORT_ERR_FATAL, "Cannot read boot environment list: %s", strerror(error));
	}
	error = posix_spawn_file_actions_init(&actions);
	if (error == 0) {
		error = posix_spawn_file_actions_adddup2(&actions, pipes[1], STDOUT_FILENO);
		if (error == 0)
			result = start_command(args, &actions, &pid);
		posix_spawn_file_actions_destroy(&actions);
	}
	close(pipes[1]);
	if (error != 0 || result != MPORT_OK) {
		(void)fclose(stream);
		if (error != 0)
			RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot read boot environment list: %s",
			    strerror(error));
		RETURN_CURRENT_ERROR;
	}
	while (getline(&line, &capacity, stream) != -1) {
		char *fields = line;
		const char *name = strsep(&fields, "\t");
		const char *active = strsep(&fields, "\t");
		const char *mount = strsep(&fields, "\t");

		if (fields == NULL || active == NULL || mount == NULL ||
		    strchr(active, 'T') != NULL)
			valid = false;
		else if (strcmp(name, current) == 0)
			current_ok = strcmp(active, "NR") == 0 && strcmp(mount, "/") == 0;
		else if (strcmp(name, candidate) == 0) {
			candidate_found = true;
			candidate_ok = strcmp(active, "-") == 0 && strcmp(mount, "-") == 0;
		}
	}
	valid = valid && feof(stream) && !ferror(stream);
	free(line);
	(void)fclose(stream);
	if (wait_command(pid, "bectl list") != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (!valid || !current_ok)
		RETURN_ERROR(MPORT_ERR_FATAL,
		    "Boot environment updates require the live environment to be the default with no pending trial");
	if (!created && candidate_found)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Boot environment %s already exists", candidate);
	if (created && !candidate_ok)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Boot environment %s must be inactive and unmounted",
		    candidate);
	return MPORT_OK;
}

static int
check_candidate_mount(int fd, /*@notnull@*/ const char *path, /*@notnull@*/ const char *dataset)
{
	struct statfs *mounts, candidate;
	size_t len = strlen(path);

	if (fstatfs(fd, &candidate) == -1 || strcmp(candidate.f_fstypename, "zfs") != 0 ||
	    strcmp(candidate.f_mntfromname, dataset) != 0 ||
	    strcmp(candidate.f_mntonname, path) != 0)
		RETURN_ERROR(
		    MPORT_ERR_FATAL, "The mounted candidate is not the expected ZFS filesystem");
	int count = getmntinfo(&mounts, MNT_NOWAIT);
	if (count == 0)
		RETURN_ERROR(MPORT_ERR_FATAL, "Cannot inspect candidate mount layout");
	for (int i = 0; i < count; i++) {
		const char *mount = mounts[i].f_mntonname;
		if (strncmp(mount, path, len) == 0 && mount[len] == '/')
			RETURN_ERRORX(MPORT_ERR_FATAL,
			    "Unexpected filesystem mounted inside candidate: %s", mount);
	}
	return MPORT_OK;
}

static int
apply_boot_environment(int fd, int live_registry, /*@notnull@*/ struct system_item items[],
    size_t n, mportVerbosity verbosity)
{
	pid_t pid;

	(void)fflush(NULL);
	pid = fork();
	if (pid == -1)
		RETURN_ERRORX(
		    MPORT_ERR_FATAL, "Cannot start candidate update: %s", strerror(errno));
	if (pid != 0)
		return wait_command(pid, "Candidate system update");

	close(live_registry);
	if (fchdir(fd) == -1 || chroot(".") == -1 || chdir("/") == -1) {
		warn("Cannot enter candidate root");
		_exit(EXIT_FAILURE);
	}
	close(fd);
	/*@only@*/ mportInstance *mport = mport_instance_new();
	if (mport == NULL) {
		warnx("Out of memory");
		_exit(EXIT_FAILURE);
	}
	int result = mport_instance_init(mport, NULL, NULL, true, verbosity);
	if (result == MPORT_OK)
		result = mport_require_writable(mport);
	if (result == MPORT_OK)
		result = apply_system_catalog(mport, items, n, false, false, NULL);
	if (result != MPORT_OK)
		warnx("%s", mport_err_string());
	int close_result = mport_instance_free(mport);
	if (result == MPORT_OK && close_result != MPORT_OK)
		warnx("%s", mport_err_string());
	(void)fflush(NULL);
	_exit(result == MPORT_OK && close_result == MPORT_OK ? EXIT_SUCCESS : EXIT_FAILURE);
}

int
mport_system_upgrade_bootenv(/*@notnull@*/ char *name, /*@notnull@*/ const char *catalog,
    /*@notnull@*/ const char *signature, /*@notnull@*/ const char *key, mportVerbosity verbosity)
{
	struct system_item items[PACKAGE_LIMIT] = { 0 };
	struct registry_snapshot before, after;
	struct statfs root, registry;
	char scratch[] = "/var/run/mport-be.XXXXXXXX";
	char mountpoint[sizeof(scratch) + sizeof("/root")];
	char dataset[sizeof(root.f_mntfromname)];
	char *const create[] = { BECTL, "create", name, NULL };
	char *const mount[] = { BECTL, "mount", name, mountpoint, NULL };
	char *const unmount[] = { BECTL, "unmount", name, NULL };
	char *const activate[] = { BECTL, "activate", "-t", name, NULL };
	int jailed, printed, lock, fd = -1, result = MPORT_ERR_FATAL;
	size_t len = sizeof(jailed), n = 0;
	bool temporary_dir = false, mount_dir = false, created = false, mounted = false;

	if (geteuid() != 0 || sysctlbyname("security.jail.jailed", &jailed, &len, NULL, 0) == -1 ||
	    jailed)
		RETURN_ERROR(
		    MPORT_ERR_FATAL, "Boot environment updates require root on the ZFS host");
	if (!valid_name(name) || name[0] == '-')
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid boot environment name");
	if (statfs("/", &root) == -1 || strcmp(root.f_fstypename, "zfs") != 0)
		RETURN_ERROR(MPORT_ERR_FATAL, "Boot environment updates require a ZFS root");
	const char *current = strrchr(root.f_mntfromname, '/');
	if (current == NULL || current[1] == '\0' || strcmp(current + 1, name) == 0)
		RETURN_ERROR(
		    MPORT_ERR_FATAL, "Choose a new name for the candidate boot environment");
	printed = snprintf(dataset, sizeof(dataset), "%.*s/%s", (int)(current - root.f_mntfromname),
	    root.f_mntfromname, name);
	if (printed < 0 || (size_t)printed >= sizeof(dataset))
		RETURN_ERROR(MPORT_ERR_FATAL, "Boot environment name is too long");
	++current;
	if (check_live_mounts(&root) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	lock = open(MPORT_INST_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (lock == -1 || flock(lock, LOCK_EX | LOCK_NB) == -1 || fstatfs(lock, &registry) == -1 ||
	    strcmp(registry.f_mntonname, "/") != 0) {
		SET_ERROR(MPORT_ERR_FATAL, "Cannot lock the live package registry on the ZFS root");
		goto done;
	}
	if (check_boot_environments(current, name, false) != MPORT_OK ||
	    prepare_system_catalog(catalog, signature, key, -1, items, &n) != MPORT_OK ||
	    snapshot_registry(lock, &before) != MPORT_OK)
		goto done;
	if (run_command(create) != MPORT_OK)
		goto done;
	created = true;
	if (mkdtemp(scratch) == NULL) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Cannot create private mount directory: %s", strerror(errno));
		goto done;
	}
	temporary_dir = true;
	(void)snprintf(mountpoint, sizeof(mountpoint), "%s/root", scratch);
	if (mkdir(mountpoint, 0700) == -1) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Cannot create candidate mountpoint: %s", strerror(errno));
		goto done;
	}
	mount_dir = true;
	if (run_command(mount) != MPORT_OK)
		goto done;
	mounted = true;
	fd = open(mountpoint, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd == -1) {
		SET_ERRORX(
		    MPORT_ERR_FATAL, "Cannot open candidate mountpoint: %s", strerror(errno));
		goto done;
	}
	if (check_candidate_mount(fd, mountpoint, dataset) != MPORT_OK ||
	    apply_boot_environment(fd, lock, items, n, verbosity) != MPORT_OK)
		goto done;
	close(fd);
	fd = -1;
	mounted = false;
	if (run_command(unmount) != MPORT_OK) {
		SET_ERRORX(MPORT_ERR_FATAL, "Cannot unmount %s at %s", name, mountpoint);
		goto done;
	}
	if (check_live_mounts(&root) != MPORT_OK ||
	    check_boot_environments(current, name, true) != MPORT_OK ||
	    snapshot_registry(lock, &after) != MPORT_OK)
		goto done;
	if (!same_registry(&before, &after)) {
		SET_ERROR(MPORT_ERR_FATAL,
		    "The live package registry changed during staging; create a fresh candidate");
		goto done;
	}
	result = run_command(activate);
	if (result == MPORT_OK)
		printf("Boot environment %s is scheduled for one trial boot.\n", name);

done:
	if (fd != -1)
		close(fd);
	if (mounted) {
		char message[MPORT_ERROR_MESSAGE_MAX];
		strlcpy(message, mport_err_string(), sizeof(message));
		if (run_command(unmount) != MPORT_OK) {
			warnx("Cannot unmount %s at %s", name, mountpoint);
			mport_set_err(MPORT_ERR_FATAL, message);
		}
	}
	if (mount_dir)
		(void)rmdir(mountpoint);
	if (temporary_dir)
		(void)rmdir(scratch);
	if (created && result != MPORT_OK)
		warnx("Retained candidate boot environment %s", name);
	free_system_items(items, n);
	if (lock != -1)
		close(lock);
	return result;
}
