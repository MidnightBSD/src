/* SPDX-License-Identifier: BSD-2-Clause */

#include <sys/file.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <archive_entry.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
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

struct system_item {
	/*@only@*/ mportPackageMeta *pkg;
	int fd;
	bool installed;
	bool changed;
};

static int
verify_catalog(/*@notnull@*/ const char *catalog, /*@notnull@*/ const char *signature,
    /*@notnull@*/ const char *key, /*@out@*/ char **contents)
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
stage_bundle(int source, /*@notnull@*/ const char *name, /*@notnull@*/ const char *digest,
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
	output = mkstemp(tmp);
	if (output == -1 || unlink(tmp) == -1 || fcntl(output, F_SETFD, FD_CLOEXEC) == -1) {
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
	    strcmp(path, "/dev") == 0 || mport_starts_with("/dev/", path))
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
    /*@notnull@*/ const struct system_item *item, bool preview)
{
	sqlite3_stmt *stmt = NULL;
	struct archive_entry *entry;
	char path[FILENAME_MAX];
	int result = MPORT_ERR_FATAL, rc;
	const char *pkg = item->pkg->name;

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
run_finalizer(/*@notnull@*/ char *const argv[])
{
	char *const environment[] = { "PATH=/sbin:/bin:/usr/sbin:/usr/bin", "LC_ALL=C", NULL };
	pid_t pid;
	int status, error;

	error = posix_spawn(&pid, argv[0], NULL, NULL, argv, environment);
	if (error != 0)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Cannot run %s: %s", argv[0], strerror(error));
	while (waitpid(pid, &status, 0) == -1) {
		if (errno != EINTR)
			RETURN_ERRORX(
			    MPORT_ERR_FATAL, "Cannot wait for %s: %s", argv[0], strerror(errno));
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		RETURN_ERRORX(MPORT_ERR_FATAL, "System finalization failed in %s", argv[0]);
	return MPORT_OK;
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
		if (run_finalizer(args) != MPORT_OK)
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
		if (run_finalizer(args) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}
	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM temp.system_paths WHERE path GLOB '/boot/kernel/*'") !=
	    MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count != 0) {
		char *const args[] = { "/usr/sbin/kldxref", "/boot/kernel", NULL };
		if (run_finalizer(args) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}
	if (protect_empty_directory(mport) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	return mport_setting_set(mport, UPDATE_STATE, "ready");
}

int
mport_system_upgrade(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *catalog,
    /*@notnull@*/ const char *signature, /*@notnull@*/ const char *key, bool dry_run,
    bool bootstrap)
{
	/*@only@*/ char *contents = NULL, *parent = NULL, *state = NULL, *cursor, *line;
	struct system_item items[PACKAGE_LIMIT] = { 0 };
	struct utsname host;
	char expected[sizeof(host.release) + 64];
	struct stat root, dbdir;
	size_t n = 0;
	int repo = -1, lock = -1, installed, result = MPORT_ERR_FATAL;
	bool context = mport->systemTransaction;

	if (*mport->root != '\0')
		RETURN_ERROR(MPORT_ERR_FATAL, "The system updater must run inside the target root");
	if (uname(&host) == -1)
		RETURN_ERROR(MPORT_ERR_FATAL, strerror(errno));
	int printed = snprintf(
	    expected, sizeof(expected), "MPORT-SYSTEM-1 %s %s", host.release, host.machine);
	if (printed < 0 || (size_t)printed >= sizeof(expected))
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid system catalog target");
	if (verify_catalog(catalog, signature, key, &contents) != MPORT_OK)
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
	lock = open(MPORT_INST_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (lock == -1 || flock(lock, LOCK_EX | LOCK_NB) == -1 ||
	    fstat(mport->rootfd, &root) == -1 || fstat(lock, &dbdir) == -1 ||
	    dbdir.st_dev != root.st_dev) {
		SET_ERROR(MPORT_ERR_FATAL,
		    "System updater could not lock a registry on the target filesystem");
		goto done;
	}
	state = mport_setting_get(mport, UPDATE_STATE);
	if (state != NULL && strcmp(state, "applying") == 0) {
		SET_ERROR(MPORT_ERR_FATAL,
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
	while ((line = strsep(&cursor, "\n")) != NULL && *line != '\0') {
		char *name = strchr(line, ' ');
		if (n == PACKAGE_LIMIT || name == NULL || name - line != 64 ||
		    strspn(line, "0123456789abcdef") != 64 || !valid_name(name + 1) ||
		    strrchr(name + 1, '.') == NULL ||
		    strcmp(strrchr(name + 1, '.'), ".mport") != 0) {
			SET_ERROR(MPORT_ERR_FATAL, "Invalid bundle entry in system catalog");
			goto done;
		}
		*name++ = '\0';
		if (stage_bundle(repo, name, line, &items[n].fd) != MPORT_OK)
			goto done;
		n++;
		if (inspect_bundle(mport, &items[n - 1], host.release, dry_run) != MPORT_OK)
			goto done;
	}
	if (n == 0 || cursor != NULL) {
		SET_ERROR(MPORT_ERR_FATAL, "Empty or malformed system catalog");
		goto done;
	}
	if (check_plan(mport) != MPORT_OK)
		goto done;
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
	for (size_t i = 0; i < n; i++) {
		close(items[i].fd);
		mport_pkgmeta_free(items[i].pkg);
	}
	if (lock != -1)
		close(lock);
	if (repo != -1)
		close(repo);
	free(state);
	free(parent);
	free(contents);
	return result;
}
