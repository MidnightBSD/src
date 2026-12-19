/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2013-2015, 2021, 2023 Lucas Holt
 * Copyright (c) 2007-2009 Chris Reinhardt
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include <sys/cdefs.h>

#include "mport.h"
#include "mport_private.h"
#include "mport_lua.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/sysctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <fcntl.h>
#include <spawn.h>
#include <libgen.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <syslog.h>
#include <stdarg.h>
#include <archive_entry.h>
#include <ucl.h>
#include <pwd.h>
#include <grp.h>
#include <libutil.h>
#include <limits.h>
#include <md5.h>
#include <sha256.h>

enum phase { PREINSTALL, ACTUALINSTALL, POSTINSTALL };

static int do_pre_install(mportInstance *, mportBundleRead *, mportPackageMeta *);

static int do_actual_install(mportInstance *, mportBundleRead *, mportPackageMeta *);

static int do_post_install(
    mportInstance *, mportBundleRead *, mportPackageMeta *, /*@null@*/ const char *);

static int run_postexec(mportInstance *, mportPackageMeta *);

static int run_pkg_install(mportInstance *, mportBundleRead *, mportPackageMeta *, const char *);

static int run_mtree(mportInstance *, mportBundleRead *, mportPackageMeta *);

static int get_file_count(mportInstance *, char *, int *);

static int create_package_row(/*@notnull@*/ mportInstance *, /*@notnull@*/ mportPackageMeta *);

static int create_categories(mportInstance *mport, mportPackageMeta *pkg);

static int create_conflicts(mportInstance *mport, mportPackageMeta *pkg);

static int create_depends(mportInstance *mport, mportPackageMeta *pkg);

static int create_annotations(mportInstance *mport, mportPackageMeta *pkg);

static int create_dir_asset_fd(mportInstance *, const char *, const char *, mode_t, int *);
static int apply_dir_asset_attrs(int, const mportAssetListEntry *, uid_t, gid_t, bool);
static int insert_autodir_assets(mportInstance *, sqlite3_stmt *, mportPackageMeta *,
    mportAssetList *, mportAssetList *, const char *);

static int mark_complete(mportInstance *, mportPackageMeta *);

static int mport_bundle_read_get_assetlist(
    mportInstance *mport, mportPackageMeta *pkg, mportAssetList **alist_p, enum phase);

static int copy_metafile(mportInstance *, mportBundleRead *, mportPackageMeta *, char *);

static bool is_linux_module_loaded(void);

/**
 * This is a wrapper for all bundle read install operations.  prev_version is
 * the version this install replaces when it is part of an update, else NULL.
 */
int
mport_bundle_read_install_pkg(mportInstance *mport, mportBundleRead *bundle, mportPackageMeta *pkg,
    /*@null@*/ const char *prev_version)
{
	bundle->system = mport->systemTransaction;
	if (bundle->system) {
		if (do_actual_install(mport, bundle, pkg) != MPORT_OK)
			RETURN_CURRENT_ERROR;
		return mark_complete(mport, pkg);
	}
	if (do_pre_install(mport, bundle, pkg) != MPORT_OK) {
		RETURN_CURRENT_ERROR;
	}

	if (do_actual_install(mport, bundle, pkg) != MPORT_OK) {
		RETURN_CURRENT_ERROR;
	}

	if (do_post_install(mport, bundle, pkg, prev_version) != MPORT_OK) {
		RETURN_CURRENT_ERROR;
	}

	syslog(LOG_NOTICE, "%s-%s installed", pkg->name, pkg->version);

	return MPORT_OK;
}

/* This does everything that has to happen before we start installing files.
 * We run mtree, pkg-install PRE-INSTALL, etc...
 */
static int
do_pre_install(mportInstance *mport, mportBundleRead *bundle, mportPackageMeta *pkg)
{
	char cwd[FILENAME_MAX];
	char file[FILENAME_MAX];
	mportAssetList *alist = NULL;
	mportAssetListEntry *e = NULL;
	char *age_annotation = NULL;

	/* Check for age restrictions, which are still in the bundle's stub.meta */
	if (mport_stub_annotation_get(mport, "age", &age_annotation) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (age_annotation != NULL) {
		const char *user = getlogin();
		if (user != NULL) {
			int *ages = agev_get_age_bracket(user);
			if (ages != NULL) {
				char *endptr = NULL;
				long parsed_age;
				int required_age;

				errno = 0;
				parsed_age = strtol(age_annotation, &endptr, 10);

				/* Validate that the annotation is a clean, non-negative integer
				 * within int range */
				if (errno != 0 || endptr == age_annotation || /* no digits parsed */
				    *endptr != '\0' || /* trailing garbage */
				    parsed_age < 0 || /* negative ages not allowed */
				    parsed_age > INT_MAX) { /* out of int range */
					/* format the message before freeing what it quotes */
					SET_ERRORX(MPORT_ERR_FATAL,
					    "Invalid age annotation '%s' for package %s",
					    age_annotation, pkg->name);
					free(ages);
					free(age_annotation);
					RETURN_CURRENT_ERROR;
				}

				required_age = (int)parsed_age;
				if (!mport_age_bracket_allows(ages, required_age)) {
					int user_min = ages[0];
					int user_max = ages[1];
					free(ages);
					free(age_annotation);
					RETURN_ERRORX(MPORT_ERR_FATAL,
					    "User not old enough to install this package. Required age: %d, user age bracket: %d-%d",
					    required_age, user_min, user_max);
				}
				free(ages);
			}
		}
		free(age_annotation);
	}

	/* run mtree */
	if (run_mtree(mport, bundle, pkg) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	/* lua */
	copy_metafile(mport, bundle, pkg, MPORT_LUA_PRE_INSTALL_FILE);
	copy_metafile(mport, bundle, pkg, MPORT_LUA_POST_INSTALL_FILE);
	copy_metafile(mport, bundle, pkg, MPORT_LUA_POST_DEINSTALL_FILE);
	copy_metafile(mport, bundle, pkg, MPORT_LUA_PRE_DEINSTALL_FILE);
	mport_lua_script_load(mport, pkg);
	if (mport_lua_script_run(mport, pkg, MPORT_LUA_PRE_INSTALL) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (mport_triggers_execute_perpackage(mport, pkg, MPORT_LUA_PRE_INSTALL) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	/* run pkg-install PRE-INSTALL */
	if (run_pkg_install(mport, bundle, pkg, "PRE-INSTALL") != MPORT_OK)
		RETURN_CURRENT_ERROR;

	/* Process @preexec steps */
	if (mport_bundle_read_get_assetlist(mport, pkg, &alist, PREINSTALL) != MPORT_OK)
		goto ERROR;

	(void)strlcpy(cwd, pkg->prefix, sizeof(cwd));

	if (mport_chdir(mport, cwd) != MPORT_OK) {
		if (strcmp("/compat/linux", cwd) == 0) {
			mport_mkdir("/compat");
			mport_mkdir("/compat/linux");
		} else {
			mport_mkdir(cwd);
		}
		if (mport_chdir(mport, cwd) != MPORT_OK) {
			goto ERROR;
		}
	}

	STAILQ_FOREACH (e, alist, next) {
		switch (e->type) {
		case ASSET_CWD:
			(void)strlcpy(cwd, e->data == NULL ? pkg->prefix : e->data, sizeof(cwd));
			if (mport_chdir(mport, cwd) != MPORT_OK)
				goto ERROR;

			break;
		case ASSET_PREEXEC:
			if (mport_run_asset_exec(mport, e->data, cwd, file) != MPORT_OK)
				goto ERROR;
			break;
		default:
			/* do nothing */
			break;
		}
	}

	mport_assetlist_free(alist);
	mport_pkgmeta_logevent(mport, pkg, "preexec");

	return MPORT_OK;

ERROR:
	mport_assetlist_free(alist);
	RETURN_CURRENT_ERROR;
}

/* get the file count for the progress meter */
static int
get_file_count(mportInstance *mport, char *pkg_name, int *file_total)
{
	sqlite3_stmt *count = NULL;
	int result = MPORT_OK;
	char *err = NULL;

	if (pkg_name == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "pkg_name is null");

	if (mport_db_prepare(mport->db, &count,
		"SELECT COUNT(*) FROM stub.assets WHERE (type=%i or type=%i or type=%i or type=%i or type=%i or type=%i or type=%i) AND pkg=%Q",
		ASSET_FILE, ASSET_SAMPLE, ASSET_SHELL, ASSET_FILE_OWNER_MODE,
		ASSET_SAMPLE_OWNER_MODE, ASSET_INFO, ASSET_CONFIG, pkg_name) != MPORT_OK) {
		sqlite3_finalize(count);
		RETURN_CURRENT_ERROR;
	}

	switch (sqlite3_step(count)) {
	case SQLITE_ROW:
		*file_total = sqlite3_column_int(count, 0);
		sqlite3_finalize(count);
		break;
	default:
		err = (char *)sqlite3_errmsg(mport->db);
		result = MPORT_ERR_FATAL;
		sqlite3_finalize(count);
	}

	if (result == MPORT_ERR_FATAL)
		SET_ERRORX(result, "Error reading file count %s", err);
	return result;
}

static int
create_package_row(mportInstance *mport, mportPackageMeta *pkg)
{
	if (pkg == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "pkg is null");
	if (mport->db == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "mport database is not initialized");

	/* Insert the package meta row into the packages table (We use pack here because things
	 * might have been twiddled) */
	/* Note that this will be marked as dirty by default */
	if (mport_db_do(mport->db,
		"INSERT INTO packages (pkg, version, origin, prefix, lang, options, comment, os_release, cpe, locked, deprecated, expiration_date, no_provide_shlib, flavor, automatic, install_date, type, flatsize) VALUES (%Q,%Q,%Q,%Q,%Q,%Q,%Q,%Q,%Q,0,%Q,%ld,%d,%Q,%d,%ld,%d,%ld)",
		pkg->name, pkg->version, pkg->origin, pkg->prefix, pkg->lang, pkg->options,
		pkg->comment, pkg->os_release, pkg->cpe, pkg->deprecated, pkg->expiration_date,
		pkg->no_provide_shlib, pkg->flavor, pkg->automatic, pkg->install_date,
		(int)pkg->type, pkg->flatsize) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	return MPORT_OK;
}

static int
create_depends(mportInstance *mport, mportPackageMeta *pkg)
{
	if (pkg == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "pkg is null");
	if (mport->db == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "mport database is not initialized");

	/* Insert the dependencies into the master table */
	if (mport_db_do(mport->db,
		"INSERT INTO depends (pkg, depend_pkgname, depend_pkgversion, depend_port) SELECT pkg,depend_pkgname,depend_pkgversion,depend_port FROM stub.depends WHERE pkg=%Q",
		pkg->name) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	return MPORT_OK;
}

static int
create_categories(mportInstance *mport, mportPackageMeta *pkg)
{
	if (pkg == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "pkg is null");
	if (mport->db == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "mport database is not initialized");

	/* Insert the categories into the master table */
	if (mport_db_do(mport->db,
		"INSERT INTO categories (pkg, category) SELECT pkg, category FROM stub.categories WHERE pkg=%Q",
		pkg->name) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	return MPORT_OK;
}

static int
create_conflicts(mportInstance *mport, mportPackageMeta *pkg)
{
	if (pkg == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "pkg is null");
	if (mport->db == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "mport database is not initialized");

	/* Insert the conflicts into the master table */
	if (mport_db_do(mport->db,
		"INSERT INTO conflicts (pkg, conflict_pkg, conflict_version) SELECT pkg, conflict_pkg, conflict_version FROM stub.conflicts WHERE pkg=%Q",
		pkg->name) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	return MPORT_OK;
}

static int
create_annotations(mportInstance *mport, mportPackageMeta *pkg)
{
	if (pkg == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "pkg is null");
	if (mport->db == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "mport database is not initialized");

	/* Insert the annotations into the master table */
	if (mport_db_do(mport->db,
		"INSERT OR REPLACE INTO annotation (pkg, tag, val) SELECT %Q as pkg, field as tag, value as val FROM stub.meta",
		pkg->name) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	return MPORT_OK;
}

static int
create_dir_asset_fd(
    mportInstance *mport, const char *cwd, const char *path, mode_t mode, int *dirfd)
{
	char *work = NULL;
	int fd = -1;
	int nextfd = -1;
	int len;
	int result = MPORT_OK;
	mode_t oumask;
	char *p;
	char *start;

	if (path == NULL || path[0] == '\0')
		RETURN_ERROR(MPORT_ERR_FATAL, "Directory asset path is empty");

	fd = fcntl(mport->rootfd, F_DUPFD_CLOEXEC, 0);
	if (fd == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to open install root: %s", strerror(errno));

	if (path[0] == '/') {
		work = strdup(RELATIVE_PATH(path));
		if (work == NULL)
			goto oom;
	} else {
		len = asprintf(&work, "%s/%s", RELATIVE_PATH(cwd), path);
		if (len == -1)
			goto oom;
	}

	/*
	 * Match the old mkdir -p style semantics without mutating process-wide
	 * state during the walk: intermediate directories are created with the
	 * permissive traversal mode, and the final component uses the requested
	 * mode, both filtered through the caller's current umask snapshot.
	 */
	oumask = umask(0);
	(void)umask(oumask);
	for (p = work;;) {
		mode_t mkdir_mode;
		int final_component;
		char save;

		while (*p == '/')
			p++;
		if (*p == '\0')
			break;

		start = p;
		while (*p != '/' && *p != '\0')
			p++;

		save = *p;
		*p = '\0';
		if (strcmp(start, ".") == 0) {
			/* nothing */
		} else if (strcmp(start, "..") == 0) {
			*p = save;
			goto unsafe_path;
		} else {
			final_component = (save == '\0');
			mkdir_mode = final_component ? mode : S_IRWXU | S_IRWXG | S_IRWXO;
			mkdir_mode &= ~oumask;

			if (mkdirat(fd, start, mkdir_mode) == -1 && errno != EEXIST) {
				*p = save;
				goto mkdir_error;
			}
			nextfd = openat(fd, start, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			/*
			 * A pre-existing intermediate component may be a symlink
			 * to a directory, e.g. /usr/local/etc/namedb pointing into
			 * a chroot.  Follow it like mkdir -p does; O_DIRECTORY
			 * still rejects anything that does not resolve to a
			 * directory.  The final component stays O_NOFOLLOW so the
			 * fd-based chown/chmod cannot be redirected through a
			 * swapped-in link.
			 */
			if (nextfd == -1 && !final_component && (errno == EMLINK || errno == ELOOP))
				nextfd = openat(fd, start, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
			if (nextfd == -1) {
				*p = save;
				goto open_error;
			}

			close(fd);
			fd = nextfd;
			nextfd = -1;
		}

		*p = save;
		if (*p == '\0')
			break;
	}

	*dirfd = fd;
	fd = -1;
	goto out;

oom:
	result = SET_ERROR(MPORT_ERR_FATAL, "Out of memory");
	goto err;
unsafe_path:
	result = SET_ERRORX(MPORT_ERR_FATAL, "Refusing unsafe directory path %s", path);
	goto err;
mkdir_error:
	result =
	    SET_ERRORX(MPORT_ERR_FATAL, "Unable to create directory %s: %s", path, strerror(errno));
	goto err;
open_error:
	result =
	    SET_ERRORX(MPORT_ERR_FATAL, "Unable to open directory %s: %s", path, strerror(errno));
	goto err;
err:
	if (nextfd != -1)
		close(nextfd);
	if (fd != -1)
		close(fd);
out:
	free(work);
	return result;
}

static int
apply_dir_asset_attrs(int dirfd, /*@notnull@*/ /*@observer@*/ /*@in@*/ const mportAssetListEntry *e,
    uid_t default_uid, gid_t default_gid, bool system)
{
	struct stat sb;
	mode_t *dirset = NULL;
	mode_t dirnewmode;
	uid_t dir_uid = default_uid;
	gid_t dir_gid = default_gid;
	bool immutable;

	if (fstat(dirfd, &sb) == -1)
		RETURN_ERRORX(
		    MPORT_ERR_FATAL, "Unable to stat directory %s: %s", e->data, strerror(errno));
	if (!S_ISDIR(sb.st_mode))
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s is not a directory", e->data);
	immutable = system && (sb.st_flags & (SF_IMMUTABLE | UF_IMMUTABLE)) != 0;

	if (e->mode != NULL && e->mode[0] != '\0') {
		dirset = setmode(e->mode);
		if (dirset == NULL)
			RETURN_ERROR(MPORT_ERR_FATAL, "Unable to set mode");
		dirnewmode = getmode(dirset, sb.st_mode);
		free(dirset);
		dirset = NULL;
		/* Reapplying the same mode can fail on immutable system directories. */
		if ((!immutable || (sb.st_mode & ALLPERMS) != (dirnewmode & ALLPERMS)) &&
		    fchmod(dirfd, dirnewmode) == -1)
			RETURN_ERRORX(MPORT_ERR_FATAL,
			    "Unable to set permissions on directory %s: %s", e->data,
			    strerror(errno));
	}

	if (e->owner != NULL && e->owner[0] != '\0')
		dir_uid = mport_get_uid(e->owner);
	if (e->group != NULL && e->group[0] != '\0')
		dir_gid = mport_get_gid(e->group);

	if (((e->owner != NULL && e->owner[0] != '\0') ||
		(e->group != NULL && e->group[0] != '\0')) &&
	    (!immutable || sb.st_uid != dir_uid || sb.st_gid != dir_gid)) {
		if (fchown(dirfd, dir_uid, dir_gid) == -1)
			RETURN_ERROR(MPORT_ERR_FATAL, "Unable to change owner");
	}

	return (MPORT_OK);
}

static int
create_sample_file(/*@notnull@*/ /*@observer@*/ const mportInstance *mport,
    /*@notnull@*/ /*@observer@*/ const char *cwd,
    /*@notnull@*/ /*@observer@*/ const mportAssetListEntry *asset,
    /*@notnull@*/ /*@observer@*/ const char *sample, int samplefd)
/*@requires maxRead(sample) >= 0 @*/
{
	char target[FILENAME_MAX];
	const char *data = asset->data;
	const char *dest;
	/*@only@*/ /*@null@*/ char *dir = NULL;
	struct stat sb;
	int len, targetfd, result;

	dest = data + strcspn(data, " \t");
	dest += strspn(dest, " \t");
	if (*dest == '\0') {
		const char *name = strrchr(sample, '/');
		const char *suffix = strcasestr(name == NULL ? sample : name + 1, ".sample");

		if (suffix == NULL)
			return MPORT_OK;
		len = snprintf(target, sizeof(target), "%s%.*s", data[0] == '/' ? mport->root : "",
		    (int)(suffix - sample), sample);
	} else {
		size_t destlen = strcspn(dest, " \t");

		if (destlen >= sizeof(target))
			RETURN_ERROR(MPORT_ERR_FATAL, "Sample destination path is too long");
		if (*dest == '/')
			len = snprintf(
			    target, sizeof(target), "%s%.*s", mport->root, (int)destlen, dest);
		else
			len = snprintf(target, sizeof(target), "%s%s/%.*s", mport->root, cwd,
			    (int)destlen, dest);
	}
	if (len < 0 || (size_t)len >= sizeof(target))
		RETURN_ERROR(MPORT_ERR_FATAL, "Sample destination path is too long");
	if (mport_file_exists(target) != 0)
		return MPORT_OK;

	/* Read the final metadata after the installer's chown and chmod. */
	if (samplefd == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Sample %s is not a regular file", sample);
	if (fstat(samplefd, &sb) == -1)
		RETURN_ERRORX(
		    MPORT_ERR_FATAL, "Unable to stat sample %s: %s", sample, strerror(errno));
	if (!S_ISREG(sb.st_mode))
		RETURN_ERRORX(MPORT_ERR_FATAL, "Sample %s is not a regular file", sample);

	dir = mport_directory(target);
	if (dir != NULL) {
		(void)mport_mkdir(dir);
		free(dir);
	}

	/* Keep the new file inaccessible until its contents and ownership are set. */
	targetfd = open(target, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, (mode_t)0);
	if (targetfd == -1) {
		if (errno == EEXIST)
			return MPORT_OK;
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to create %s: %s", target, strerror(errno));
	}

	result = mport_copy_fd(samplefd, targetfd);
	if (result == MPORT_OK &&
	    (fchown(targetfd, sb.st_uid, sb.st_gid) == -1 ||
		fchmod(targetfd, sb.st_mode & ALLPERMS) == -1))
		result = SET_ERRORX(
		    MPORT_ERR_FATAL, "Unable to set attributes on %s: %s", target, strerror(errno));
	if (result != MPORT_OK)
		(void)funlinkat(AT_FDCWD, target, targetfd, 0);
	(void)close(targetfd);
	return result;
}

/**
 * Get the list of assets (plist entries) from the stub attached database (package we are
 * installing) filtered on entries that are not pre/post exec groups.
 */
static int
mport_bundle_read_get_assetlist(
    mportInstance *mport, mportPackageMeta *pkg, mportAssetList **alist_p, enum phase state)
{
	mportAssetList *alist;
	sqlite3_stmt *stmt = NULL;
	int result = MPORT_OK;
	char *err;

	if ((alist = mport_assetlist_new()) == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");

	*alist_p = alist;

	if (state == PREINSTALL) {
		if (mport_db_prepare(mport->db, &stmt,
			"SELECT type,data,checksum,owner,grp,mode FROM stub.assets WHERE pkg=%Q and type in (%d, %d)",
			pkg->name, ASSET_CWD, ASSET_PREEXEC) != MPORT_OK) {
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		}
	} else if (state == ACTUALINSTALL) {
		if (mport_db_prepare(mport->db, &stmt,
			"SELECT type,data,checksum,owner,grp,mode FROM stub.assets WHERE pkg=%Q and type not in (%d, %d, %d, %d)",
			pkg->name, ASSET_PREEXEC, ASSET_POSTEXEC, ASSET_LDCONFIG,
			ASSET_LDCONFIG_LINUX) != MPORT_OK) {
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		}
	} else if (state == POSTINSTALL) {
		if (mport_db_prepare(mport->db, &stmt,
			"SELECT type,data,checksum,owner,grp,mode FROM stub.assets WHERE pkg=%Q and type in (%d, %d, %d, %d, %d, %d, %d, %d, %d)",
			pkg->name, ASSET_CWD, ASSET_POSTEXEC, ASSET_LDCONFIG, ASSET_LDCONFIG_LINUX,
			ASSET_GLIB_SCHEMAS, ASSET_INFO, ASSET_TOUCH, ASSET_KLD,
			ASSET_DESKTOP_FILE_UTILS) != MPORT_OK) {
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		}
	}

	if (stmt == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "Statement was null");
	}

	while (1) {
		mportAssetListEntry *e;

		int ret = sqlite3_step(stmt);

		if (ret == SQLITE_BUSY || ret == SQLITE_LOCKED) {
			sleep(5);
			ret = sqlite3_step(stmt);
		}

		if (ret == SQLITE_DONE)
			break;

		if (ret != SQLITE_ROW) {
			err = (char *)sqlite3_errmsg(mport->db);
			result = MPORT_ERR_FATAL;
			break; // we finalize below
		}

		e = (mportAssetListEntry *)calloc(1, sizeof(mportAssetListEntry));

		if (e == NULL) {
			err = "Out of memory";
			result = MPORT_ERR_FATAL;
			break; // we finalize below
		}

		e->type = (mportAssetListEntryType)sqlite3_column_int(stmt, 0);
		const unsigned char *data = sqlite3_column_text(stmt, 1);
		const unsigned char *checksum = sqlite3_column_text(stmt, 2);
		const unsigned char *owner = sqlite3_column_text(stmt, 3);
		const unsigned char *group = sqlite3_column_text(stmt, 4);
		const unsigned char *mode = sqlite3_column_text(stmt, 5);

		e->data = (data == NULL) ? NULL : strdup((char *)data);
		if (checksum != NULL)
			strlcpy(e->checksum, checksum, 65);
		if (owner != NULL)
			strlcpy(e->owner, owner, MAXLOGNAME);
		if (group != NULL)
			strlcpy(e->group, group, MAXLOGNAME * 2);
		if (mode != NULL)
			strlcpy(e->mode, mode, 5);

		STAILQ_INSERT_TAIL(alist, e, next);
	}

	sqlite3_finalize(stmt);

	if (result == MPORT_ERR_FATAL)
		SET_ERRORX(result, "Error reading assets %s", err);
	return result;
}

static int
do_actual_install(mportInstance *mport, mportBundleRead *bundle, mportPackageMeta *pkg)
{
	mportAssetList *alist = NULL;
	mportAssetListEntry *e = NULL;
	int file_total;
	int file_count = 0;
	struct archive_entry *entry;
	char *orig_cwd = NULL;
	uid_t owner = 0; /* root */
	gid_t group = 0; /* wheel */
	struct stat sb;
	mode_t *set = NULL;
	mode_t newmode;
	char *mode = NULL;
	int filefd = -1;
	char file[FILENAME_MAX], cwd[FILENAME_MAX];
	sqlite3_stmt *insert = NULL;
	mportAssetList *autodirs = NULL;
	char *filePtr = NULL, *cwdPtr = NULL;
	bool in_transaction = false;

	/* sadly, we can't just use abs pathnames, because it will break hardlinks */
	orig_cwd = getcwd(NULL, 0);

	if (get_file_count(mport, pkg->name, &file_total) != MPORT_OK)
		goto ERROR;

	mport_call_progress_init_cb(mport, "Installing %s-%s", pkg->name, pkg->version);

	if (mport_bundle_read_get_assetlist(mport, pkg, &alist, ACTUALINSTALL) != MPORT_OK)
		goto ERROR;

	if ((autodirs = mport_assetlist_new()) == NULL)
		goto ERROR;

	/* Register the package and its assets atomically: a failure anywhere
	 * below must not leave a packages row without its assets. IMMEDIATE
	 * takes the write lock now rather than at the first insert. */
	if (mport_db_do(mport->db, "BEGIN IMMEDIATE TRANSACTION") != MPORT_OK)
		goto ERROR;
	in_transaction = true;

	if (create_package_row(mport, pkg) != MPORT_OK)
		goto ERROR;

	if (create_depends(mport, pkg) != MPORT_OK)
		goto ERROR;

	if (create_categories(mport, pkg) != MPORT_OK)
		goto ERROR;

	if (create_conflicts(mport, pkg) != MPORT_OK)
		goto ERROR;

	if (create_annotations(mport, pkg) != MPORT_OK)
		goto ERROR;

	if (mport_shlibs_register(mport, pkg) != MPORT_OK)
		goto ERROR;

	/* Insert the assets into the master table. We do this one by one because we want to insert
	 * file assets as absolute paths. */
	if (mport_db_prepare(mport->db, &insert,
		"INSERT INTO assets (pkg, type, data, checksum, owner, grp, mode) values (%Q,?,?,?,?,?,?)",
		pkg->name) != MPORT_OK)
		goto ERROR;

	(void)strlcpy(cwd, pkg->prefix, sizeof(cwd));

	if (mport_chdir(mport, cwd) != MPORT_OK)
		goto ERROR;

	STAILQ_FOREACH (e, alist, next) {
		switch (e->type) {
		case ASSET_CWD:
			(void)strlcpy(cwd, e->data == NULL ? pkg->prefix : e->data, sizeof(cwd));
			if (mport_chdir(mport, cwd) != MPORT_OK)
				goto ERROR;
			break;
		case ASSET_CHMOD:
			if (mode != NULL)
				free(mode);
			/* TODO: should we reset the mode rather than NULL here */
			if (e->data == NULL)
				mode = NULL;
			else
				mode = strdup(e->data);
			break;
		case ASSET_CHOWN:
			owner = mport_get_uid(e->data);
			break;
		case ASSET_CHGRP:
			group = mport_get_gid(e->data);
			break;
		case ASSET_DIR:
		case ASSET_DIRRM:
		case ASSET_DIRRMTRY:
		case ASSET_DIR_OWNER_MODE: {
			int dirfd = -1;
			if (create_dir_asset_fd(mport, cwd, e->data, S_IRWXU | S_IRWXG | S_IRWXO,
				&dirfd) != MPORT_OK)
				goto ERROR;
			if (e->data != NULL && e->data[0] == '/') {
				mport_triggers_touch_dir(mport, e->data);
			} else if (e->data != NULL) {
				(void)snprintf(file, FILENAME_MAX, "%s/%s", cwd, e->data);
				mport_triggers_touch_dir(mport, file);
			}
			if (apply_dir_asset_attrs(
				dirfd, e, owner, group, mport->systemTransaction) != MPORT_OK) {
				close(dirfd);
				goto ERROR;
			}
			close(dirfd);
		} break;
		case ASSET_EXEC:
			if (mport_run_asset_exec(mport, e->data, cwd, file) != MPORT_OK)
				goto ERROR;
			break;
		case ASSET_CONFIG: {
			char path[FILENAME_MAX];

			if (e->data == NULL) {
				SET_ERROR(MPORT_ERR_FATAL, "Configuration asset has no path");
				goto ERROR;
			}
			if (mport_config_path(cwd, e->data, path, sizeof(path)) != MPORT_OK ||
			    mport_bundle_read_next_entry(bundle, &entry) != MPORT_OK)
				goto ERROR;
			if (entry == NULL) {
				SET_ERROR(MPORT_ERR_FATAL, "Missing configuration payload");
				goto ERROR;
			}
			if (mport_config_install(mport, bundle, entry, pkg->name, path, e, false) !=
			    MPORT_OK)
				goto ERROR;
			if (snprintf(file, sizeof(file), "%s%s", mport->root, path) >=
			    (int)sizeof(file)) {
				SET_ERROR(MPORT_ERR_FATAL, "Configuration path is too long");
				goto ERROR;
			}
			(mport->progress_step_cb)(++file_count, file_total, path);
			break;
		}
		case ASSET_FILE_OWNER_MODE:
			/* FALLS THROUGH */
		case ASSET_FILE:
			/* FALLS THROUGH */
		case ASSET_SHELL:
			/* FALLS THROUGH */
		case ASSET_SAMPLE:
			/* FALLS THROUGH */
		case ASSET_INFO:
			/* FALLS THROUGH */
		case ASSET_SAMPLE_OWNER_MODE:
			if (mport_bundle_read_next_entry(bundle, &entry) != MPORT_OK)
				goto ERROR;

			if (e->data == NULL) {
				SET_ERROR(
				    MPORT_ERR_FATAL, "Corrupt bundle: file asset has no path");
				goto ERROR;
			}

			if (mport->systemTransaction) {
				char path[FILENAME_MAX];
				if (mport_config_path(cwd, e->data, path, sizeof(path)) != MPORT_OK)
					goto ERROR;
				if (snprintf(file, sizeof(file), "%s%s", mport->root, path) >=
				    (int)sizeof(file)) {
					SET_ERROR(MPORT_ERR_FATAL, "System file path is too long");
					goto ERROR;
				}
			} else if (e->data[0] == '/') {
				(void)snprintf(file, FILENAME_MAX, "%s", e->data);
			} else {
				(void)snprintf(
				    file, FILENAME_MAX, "%s%s/%s", mport->root, cwd, e->data);
			}

			if (e->type == ASSET_SAMPLE || e->type == ASSET_SAMPLE_OWNER_MODE)
				for (int ch = 0; ch < FILENAME_MAX; ch++) {
					if (file[ch] == '\0')
						break;
					if (file[ch] == ' ' || file[ch] == '\t') {
						file[ch] = '\0';
						break;
					}
				}

			/* the directory gaining this file, without the install root,
			 * for the per-transaction triggers */
			if (e->data[0] == '/')
				mport_triggers_touch_file(mport, file);
			else
				mport_triggers_touch_file(mport, file + strlen(mport->root));

			if (entry == NULL) {
				SET_ERROR(MPORT_ERR_FATAL, "Unexpected EOF with archive file");
				goto ERROR;
			}

			const char *symlink = archive_entry_symlink(entry);
			const char *hardlink = archive_entry_hardlink(entry);
			bool system_symlink = mport->systemTransaction && symlink != NULL;
			bool system_hardlink = mport->systemTransaction && hardlink != NULL;
			if (system_symlink)
				mport_system_link_digest(symlink, e->checksum);
			if (system_hardlink) {
				char target[FILENAME_MAX];
				if (mport_config_path(cwd, hardlink, target, sizeof(target)) !=
				    MPORT_OK)
					goto ERROR;
				/* The signed plan allows hardlinks only to an earlier payload. */
				archive_entry_set_hardlink(entry, target);
			}

			archive_entry_set_pathname(entry, file);

			if (mport_bundle_read_extract_next_file(bundle, entry) != MPORT_OK)
				goto ERROR;

			if (!system_symlink && e->checksum[0] != '\0') {
				char hash[65];
				if (strlen(e->checksum) < 34) {
					if (MD5File(file, hash) == NULL) {
						SET_ERRORX(MPORT_ERR_FATAL, "Could not MD5 %s: %s",
						    file, strerror(errno));
						goto ERROR;
					}
				} else {
					if (SHA256_File(file, hash) == NULL) {
						SET_ERRORX(MPORT_ERR_FATAL,
						    "Could not SHA256 %s: %s", file,
						    strerror(errno));
						goto ERROR;
					}
				}
				if (strcmp(hash, e->checksum) != 0) {
					SET_ERRORX(MPORT_ERR_FATAL,
					    "Checksum mismatch for %s: expected %s but got %s",
					    file, e->checksum, hash);
					goto ERROR;
				}
			}

			if (insert_autodir_assets(mport, insert, pkg, alist, autodirs, file) !=
			    MPORT_OK)
				goto ERROR;

			/*
			 * Open the freshly extracted file with O_NOFOLLOW before
			 * touching its ownership or mode. Operating on the file
			 * descriptor (fchown/fchmod) instead of re-resolving the
			 * path closes a symlink TOCTOU: an attacker who replaces the
			 * file with a symlink after extraction cannot redirect the
			 * privileged chown/chmod at another file. O_NONBLOCK avoids
			 * blocking if the path was swapped for a FIFO. This mirrors
			 * the fd-based directory handling in apply_dir_asset_attrs().
			 * A symlink final component (EMLINK/ELOOP) or any other
			 * non-regular file is left unmodified, as before, but is
			 * still recorded in the database below.
			 */
			if (system_symlink || system_hardlink) {
				(mport->progress_step_cb)(++file_count, file_total, file);
				break;
			}
			filefd = open(file, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
			if (filefd == -1 && errno != EMLINK && errno != ELOOP) {
				SET_ERRORX(MPORT_ERR_FATAL, "Unable to open file %s: %s", file,
				    strerror(errno));
				goto ERROR;
			}
			if (filefd != -1 && fstat(filefd, &sb) != 0) {
				SET_ERRORX(MPORT_ERR_FATAL, "Unable to stat file %s", file);
				goto ERROR;
			}

			if (filefd != -1 && S_ISREG(sb.st_mode)) {
				if (e->type == ASSET_FILE_OWNER_MODE ||
				    e->type == ASSET_SAMPLE_OWNER_MODE) {
					/* Test for owner and group settings, otherwise roll with
					 * our default. */
					if (e->owner != NULL && e->group != NULL &&
					    e->owner[0] != '\0' && e->group[0] != '\0') {
#ifdef DEBUG
						mport_call_msg_cb(mport, "owner %s and group %s\n",
						    e->owner, e->group);
#endif
						if (fchown(filefd, mport_get_uid(e->owner),
							mport_get_gid(e->group)) == -1) {
							SET_ERROR(MPORT_ERR_FATAL,
							    "Unable to change owner");
							goto ERROR;
						}
					} else if (e->owner != NULL && e->owner[0] != '\0') {
#ifdef DEBUG
						mport_call_msg_cb(mport, "owner %s\n", e->owner);
#endif
						if (fchown(filefd, mport_get_uid(e->owner),
							group) == -1) {
							SET_ERROR(MPORT_ERR_FATAL,
							    "Unable to change owner");
							goto ERROR;
						}
					} else if (e->group != NULL && e->group[0] != '\0') {
#ifdef DEBUG
						mport_call_msg_cb(mport, "group %s\n", e->group);
#endif
						if (fchown(filefd, owner,
							mport_get_gid(e->group)) == -1) {
							SET_ERROR(MPORT_ERR_FATAL,
							    "Unable to change owner");
							goto ERROR;
						}
					} else {
						// use default.
						if (fchown(filefd, owner, group) == -1) {
							SET_ERROR(MPORT_ERR_FATAL,
							    "Unable to change owner");
							goto ERROR;
						}
					}
				} else {
					/* Set the owner and group */
					if (fchown(filefd, owner, group) == -1) {
						SET_ERRORX(MPORT_ERR_FATAL,
						    "Unable to set permissions on file %s", file);
						goto ERROR;
					}
				}

				/* Set the file permissions, assumes non NFSv4 */
				if (mode != NULL ||
				    (e->mode != NULL && e->mode[0] != '\0' &&
					(e->type == ASSET_SAMPLE_OWNER_MODE ||
					    e->type == ASSET_FILE_OWNER_MODE))) {
					if (fstat(filefd, &sb)) {
						SET_ERRORX(MPORT_ERR_FATAL,
						    "Unable to stat file %s", file);
						goto ERROR;
					}
					if ((e->type == ASSET_SAMPLE_OWNER_MODE ||
						e->type == ASSET_FILE_OWNER_MODE) &&
					    e->mode != NULL && e->mode[0] != '\0') {
#ifdef DEBUG
						mport_call_msg_cb(mport,
						    "sample or file owner mode %s\n", e->mode);
#endif
						if ((set = setmode(e->mode)) == NULL) {
							SET_ERROR(
							    MPORT_ERR_FATAL, "Unable to set mode");
							goto ERROR;
						}
					} else {
#ifdef DEBUG
						mport_call_msg_cb(mport, "mode %s\n", e->mode);
#endif
						if ((set = setmode(mode)) == NULL) {
							SET_ERROR(
							    MPORT_ERR_FATAL, "Unable to set mode");
							goto ERROR;
						}
					}
					newmode = getmode(set, sb.st_mode);
					free(set);

					if (fchmod(filefd, newmode)) {
						SET_ERROR(MPORT_ERR_FATAL,
						    "Unable to set file permissions");
						goto ERROR;
					}
				}

				/* shell registration */
				if (e->type == ASSET_SHELL &&
				    mport_shell_register(file) != MPORT_OK) {
					goto ERROR;
				}

				/* age restriction */
				char *age_annotation = NULL;
				if (mport_annotation_get(
					mport, pkg->name, "age", &age_annotation) == MPORT_OK &&
				    age_annotation != NULL) {
					if (strncmp(file, "/usr/local/bin/", 15) == 0 ||
					    strncmp(file, "/usr/local/sbin/", 16) == 0) {
						char *endptr = NULL;
						long parsed_age;
						int required_age;

						errno = 0;
						parsed_age = strtol(age_annotation, &endptr, 10);

						if (errno != 0 || endptr == age_annotation ||
						    *endptr != '\0' || parsed_age < 0 ||
						    parsed_age > INT_MAX) {
							mport_call_msg_cb(mport,
							    "Invalid age annotation '%s' for package %s, skipping ACLs.",
							    age_annotation, pkg->name);
						} else {
							required_age = (int)parsed_age;
							const char *age_groups[] = { "age4p",
								"age13p", "age16p", "age18p" };
							const int ages[] = { 4, 13, 16, 18 };
							char setfacl_buf[FILENAME_MAX];
							const char *setfacl_bin =
							    mport_tool_path(NULL, MPORT_SETFACL_BIN,
								setfacl_buf, sizeof(setfacl_buf));

							/* no setfacl(1): install without the ACLs
							 */
							if (setfacl_bin == NULL)
								mport_call_msg_cb(mport,
								    "%s not found; skipping age restriction ACLs on %s",
								    MPORT_SETFACL_BIN, file);

							for (size_t i = 0; setfacl_bin != NULL &&
							    i < sizeof(ages) / sizeof(ages[0]);
							    i++) {
								if (ages[i] < required_age) {
									pid_t pid;
									int ret;
									char acl_spec[32];

									/* ZFS ACL */
									snprintf(acl_spec,
									    sizeof(acl_spec),
									    "g:%s:r-x:deny",
									    age_groups[i]);
									char *const zfs_args[] = {
										(char *)setfacl_bin,
										"-m", acl_spec,
										(char *)file, NULL
									};
									if ((ret = posix_spawn(&pid,
										 setfacl_bin, NULL,
										 NULL, zfs_args,
										 NULL)) == 0) {
										waitpid(
										    pid, &ret, 0);
									}

									if (ret != 0) {
										/* UFS ACL */
										snprintf(acl_spec,
										    sizeof(
											acl_spec),
										    "group:%s:---",
										    age_groups[i]);
										char *const
										    ufs_args[] = {
											    (char *)
												setfacl_bin,
											    "-m",
											    acl_spec,
											    (char *)
												file,
											    NULL
										    };
										if ((ret = posix_spawn(
											 &pid,
											 setfacl_bin,
											 NULL, NULL,
											 ufs_args,
											 NULL)) ==
										    0) {
											waitpid(pid,
											    &ret,
											    0);
											if (ret !=
											    0) {
												mport_call_msg_cb(
												    mport,
												    "Could not set ACLs for age restriction on %s for group %s",
												    file,
												    age_groups
													[i]);
											}
										} else {
											mport_call_msg_cb(
											    mport,
											    "Could not set ACLs for age restriction on %s for group %s",
											    file,
											    age_groups
												[i]);
										}
									}
								}
							}
						}
					}
					free(age_annotation);
				}
			}

			/* for sample files, if we don't have an existing file, make a new one */
			if ((e->type == ASSET_SAMPLE || e->type == ASSET_SAMPLE_OWNER_MODE) &&
			    create_sample_file(mport, cwd, e, file, filefd) != MPORT_OK)
				goto ERROR;

			if (filefd != -1) {
				close(filefd);
				filefd = -1;
			}

			(mport->progress_step_cb)(++file_count, file_total, file);

			break;
		default:
			/* do nothing */
			break;
		}

		/* insert this asset into the master database */
		filePtr = strdup(file);
		cwdPtr = strdup(cwd);
		if (filePtr == NULL || cwdPtr == NULL) {
			SET_ERROR(MPORT_ERR_FATAL, "Out of memory.");
			goto ERROR;
		}

		char dir[FILENAME_MAX];
		if (sqlite3_bind_int(insert, 1, (int)e->type) != SQLITE_OK) {
			SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			goto ERROR;
		}
		if (e->type == ASSET_FILE || e->type == ASSET_SAMPLE || e->type == ASSET_SHELL ||
		    e->type == ASSET_FILE_OWNER_MODE || e->type == ASSET_SAMPLE_OWNER_MODE ||
		    e->type == ASSET_INFO || e->type == ASSET_CONFIG) {
			/* don't put the root in the database! */
			if (sqlite3_bind_text(insert, 2, filePtr + strlen(mport->root), -1,
				SQLITE_STATIC) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}

			if (sqlite3_bind_text(insert, 3, e->checksum, -1, SQLITE_STATIC) !=
			    SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}

			if (e->owner != NULL) {
				if (sqlite3_bind_text(insert, 4, e->owner, -1, SQLITE_STATIC) !=
				    SQLITE_OK) {
					SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
					goto ERROR;
				}
			} else {
				if (sqlite3_bind_null(insert, 4) != SQLITE_OK) {
					SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
					goto ERROR;
				}
			}

			if (e->group != NULL) {
				if (sqlite3_bind_text(insert, 5, e->group, -1, SQLITE_STATIC) !=
				    SQLITE_OK) {
					SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
					goto ERROR;
				}
			} else {
				if (sqlite3_bind_null(insert, 5) != SQLITE_OK) {
					SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
					goto ERROR;
				}
			}

			if (e->mode != NULL) {
				if (sqlite3_bind_text(insert, 6, e->mode, -1, SQLITE_STATIC) !=
				    SQLITE_OK) {
					SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
					goto ERROR;
				}
			} else {
				if (sqlite3_bind_null(insert, 6) != SQLITE_OK) {
					SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
					goto ERROR;
				}
			}
		} else if (e->type == ASSET_DIR || e->type == ASSET_DIRRM ||
		    e->type == ASSET_DIRRMTRY || e->type == ASSET_DIR_OWNER_MODE) {
			/* if data starts with /, it's most likely an absolute path. Don't prepend
			 * cwd */
			if (e->data != NULL && e->data[0] == '/')
				(void)snprintf(dir, FILENAME_MAX, "%s", e->data);
			else
				(void)snprintf(dir, FILENAME_MAX, "%s/%s", cwdPtr, e->data);

			if (sqlite3_bind_text(insert, 2, dir, -1, SQLITE_STATIC) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}

			if (sqlite3_bind_null(insert, 3) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}

			if (sqlite3_bind_null(insert, 4) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}

			if (sqlite3_bind_null(insert, 5) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}

			if (sqlite3_bind_null(insert, 6) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}
		} else {
			if (sqlite3_bind_text(insert, 2, e->data, -1, SQLITE_STATIC) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}

			if (sqlite3_bind_null(insert, 3) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}

			if (sqlite3_bind_null(insert, 4) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}

			if (sqlite3_bind_null(insert, 5) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}

			if (sqlite3_bind_null(insert, 6) != SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
				goto ERROR;
			}
		}

		if (sqlite3_step(insert) != SQLITE_DONE) {
			SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			goto ERROR;
		}

		sqlite3_clear_bindings(insert);
		sqlite3_reset(insert);

		free(filePtr);
		filePtr = NULL;
		free(cwdPtr);
		cwdPtr = NULL;
	}

	if (mport_db_do(mport->db, "COMMIT") != MPORT_OK) {
		SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		goto ERROR;
	}
	in_transaction = false;
	sqlite3_finalize(insert);

	mport_pkgmeta_logevent(mport, pkg, "Installed");

	(mport->progress_free_cb)();
	(void)mport_chdir(NULL, orig_cwd);
	free(orig_cwd);
	mport_assetlist_free(autodirs);
	mport_assetlist_free(alist);
	return (MPORT_OK);

ERROR:
	if (filefd != -1)
		close(filefd);
	sqlite3_finalize(insert);
	/* the ROLLBACK must not clobber the error that got us here */
	if (in_transaction)
		(void)sqlite3_exec(mport->db, "ROLLBACK", NULL, NULL, NULL);
	(mport->progress_free_cb)();
	free(filePtr);
	free(cwdPtr);
	free(orig_cwd);
	mport_assetlist_free(autodirs);
	mport_assetlist_free(alist);

	RETURN_CURRENT_ERROR;
}

static int
copy_metafile(mportInstance *mport, mportBundleRead *bundle, mportPackageMeta *pkg, char *type)
{
	char from[FILENAME_MAX];
	char to[FILENAME_MAX];
	char todir[FILENAME_MAX];

	(void)snprintf(from, FILENAME_MAX, "%s/%s/%s-%s/%s", bundle->tmpdir, MPORT_STUB_INFRA_DIR,
	    pkg->name, pkg->version, type);
	if (mport_file_exists(from)) {
		(void)snprintf(todir, FILENAME_MAX, "%s%s/%s-%s", mport->root, MPORT_INST_INFRA_DIR,
		    pkg->name, pkg->version);
		(void)snprintf(to, FILENAME_MAX, "%s%s/%s-%s/%s", mport->root, MPORT_INST_INFRA_DIR,
		    pkg->name, pkg->version, type);
		if (mport_mkdir(todir) != MPORT_OK)
			RETURN_CURRENT_ERROR;
		if (mport_copy_file(from, to) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}
	return (MPORT_OK);
}

static int
mark_complete(mportInstance *mport, mportPackageMeta *pkg)
{
	if (mport_db_do(mport->db, "UPDATE packages SET status='clean' WHERE pkg=%Q", pkg->name) !=
	    MPORT_OK) {
		SET_ERROR(MPORT_ERR_FATAL, "Unable to mark package clean");
		RETURN_CURRENT_ERROR;
	}

	return (MPORT_OK);
}

static void
normalize_dir_path(char *path)
{
	size_t len;

	len = strlen(path);
	while (len > 1 && path[len - 1] == '/') {
		path[len - 1] = '\0';
		len--;
	}
}

static void
parent_dir(char *path)
{
	char *slash;

	normalize_dir_path(path);
	if (strcmp(path, "/") == 0)
		return;

	slash = strrchr(path, '/');
	if (slash == NULL || slash == path)
		(void)strlcpy(path, "/", FILENAME_MAX);
	else
		*slash = '\0';
}

static bool
path_under_prefix(const char *path, const char *prefix)
{
	size_t prefix_len;

	if (path == NULL || prefix == NULL)
		return false;

	prefix_len = strlen(prefix);
	if (prefix_len == 0)
		return false;
	while (prefix_len > 1 && prefix[prefix_len - 1] == '/')
		prefix_len--;
	if (prefix_len == 1 && prefix[0] == '/')
		return path[0] == '/' && path[1] != '\0';

	return strncmp(path, prefix, prefix_len) == 0 && path[prefix_len] == '/';
}

static bool
asset_list_has_dir(mportAssetList *alist, const char *prefix, const char *dir)
{
	mportAssetListEntry *asset = NULL;

	STAILQ_FOREACH (asset, alist, next) {
		char asset_dir[FILENAME_MAX];

		if (asset == NULL)
			continue;
		if (asset->data == NULL)
			continue;
		if (asset->type != ASSET_DIR && asset->type != ASSET_DIRRM &&
		    asset->type != ASSET_DIRRMTRY && asset->type != ASSET_DIR_OWNER_MODE &&
		    asset->type != ASSET_AUTODIR)
			continue;

		if (asset->data[0] == '/')
			(void)strlcpy(asset_dir, asset->data, sizeof(asset_dir));
		else
			(void)snprintf(asset_dir, sizeof(asset_dir), "%s/%s", prefix, asset->data);
		normalize_dir_path(asset_dir);
		if (strcmp(asset_dir, dir) == 0)
			return true;
	}

	return false;
}

static int
insert_autodir(mportInstance *mport, sqlite3_stmt *insert, const char *dir)
{
	if (sqlite3_bind_int(insert, 1, ASSET_AUTODIR) != SQLITE_OK ||
	    sqlite3_bind_text(insert, 2, dir, -1, SQLITE_STATIC) != SQLITE_OK ||
	    sqlite3_bind_null(insert, 3) != SQLITE_OK ||
	    sqlite3_bind_null(insert, 4) != SQLITE_OK ||
	    sqlite3_bind_null(insert, 5) != SQLITE_OK ||
	    sqlite3_bind_null(insert, 6) != SQLITE_OK) {
		SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		return MPORT_ERR_FATAL;
	}

	if (sqlite3_step(insert) != SQLITE_DONE) {
		SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		return MPORT_ERR_FATAL;
	}

	sqlite3_clear_bindings(insert);
	sqlite3_reset(insert);
	return MPORT_OK;
}

static int
autodir_seen_add(mportAssetList *autodirs, const char *dir)
{
	mportAssetListEntry *entry;

	entry = calloc(1, sizeof(mportAssetListEntry));
	if (entry == NULL)
		return MPORT_ERR_FATAL;

	entry->type = ASSET_AUTODIR;
	entry->data = strdup(dir);
	if (entry->data == NULL) {
		free(entry);
		return MPORT_ERR_FATAL;
	}

	STAILQ_INSERT_TAIL(autodirs, entry, next);
	return MPORT_OK;
}

static int
insert_autodir_assets(mportInstance *mport, sqlite3_stmt *insert, mportPackageMeta *pkg,
    mportAssetList *alist, mportAssetList *autodirs, const char *physical_file)
{
	char logical_file[FILENAME_MAX];
	char dir[FILENAME_MAX];
	size_t root_len;
	size_t physical_len;

	if (mport == NULL || pkg == NULL || pkg->prefix == NULL || physical_file == NULL ||
	    autodirs == NULL)
		return MPORT_OK;

	root_len = strlen(mport->root);
	physical_len = strlen(physical_file);
	if (root_len > 0 && physical_len >= root_len &&
	    strncmp(physical_file, mport->root, root_len) == 0)
		(void)strlcpy(logical_file, physical_file + root_len, sizeof(logical_file));
	else
		(void)strlcpy(logical_file, physical_file, sizeof(logical_file));

	normalize_dir_path(logical_file);
	if (!path_under_prefix(logical_file, pkg->prefix))
		return MPORT_OK;

	(void)strlcpy(dir, logical_file, sizeof(dir));
	parent_dir(dir);

	while (path_under_prefix(dir, pkg->prefix)) {
		if (!mport_is_system_mtree_dir(dir) &&
		    !asset_list_has_dir(alist, pkg->prefix, dir) &&
		    !asset_list_has_dir(autodirs, pkg->prefix, dir)) {
			if (autodir_seen_add(autodirs, dir) != MPORT_OK)
				return MPORT_ERR_FATAL;
			if (insert_autodir(mport, insert, dir) != MPORT_OK)
				return MPORT_ERR_FATAL;
		}
		parent_dir(dir);
	}

	return MPORT_OK;
}

static int
do_post_install(mportInstance *mport, mportBundleRead *bundle, mportPackageMeta *pkg,
    /*@null@*/ const char *prev_version)
{

	copy_metafile(mport, bundle, pkg, MPORT_MTREE_FILE);
	copy_metafile(mport, bundle, pkg, MPORT_INSTALL_FILE);
	copy_metafile(mport, bundle, pkg, MPORT_DEINSTALL_FILE);
	copy_metafile(mport, bundle, pkg, MPORT_MESSAGE_FILE);

	if (run_postexec(mport, pkg) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	if (mport_pkg_message_display(mport, pkg,
		prev_version != NULL ? PKG_MESSAGE_UPGRADE : PKG_MESSAGE_INSTALL,
		prev_version) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	if (mport_lua_script_run(mport, pkg, MPORT_LUA_POST_INSTALL) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	if (run_pkg_install(mport, bundle, pkg, "POST-INSTALL") != MPORT_OK)
		RETURN_CURRENT_ERROR;

	if (mport_triggers_execute_perpackage(mport, pkg, MPORT_LUA_POST_INSTALL) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	mport_start_stop_service(mport, pkg, SERVICE_START);

	return mark_complete(mport, pkg);
}

static int
run_postexec(mportInstance *mport, mportPackageMeta *pkg)
{
	mportAssetList *alist = NULL;
	mportAssetListEntry *e = NULL;
	char cwd[FILENAME_MAX];
	char in[FILENAME_MAX];

	/* Process @postexec steps */
	if (mport_bundle_read_get_assetlist(mport, pkg, &alist, POSTINSTALL) != MPORT_OK)
		goto ERROR;

	(void)strlcpy(cwd, pkg->prefix, sizeof(cwd));

	if (mport_chdir(mport, cwd) != MPORT_OK)
		goto ERROR;

	STAILQ_FOREACH (e, alist, next) {
		char file[FILENAME_MAX];
		if (e->data == NULL) {
			snprintf(file, sizeof(file), "%s", mport->root);
		} else if (e->data[0] == '/') {
			snprintf(file, sizeof(file), "%s%s", mport->root, e->data);
		} else {
			snprintf(file, sizeof(file), "%s%s/%s", mport->root, pkg->prefix, e->data);
		}

		switch (e->type) {
		case ASSET_CWD:
			(void)strlcpy(cwd, e->data == NULL ? pkg->prefix : e->data, sizeof(cwd));
			if (mport_chdir(mport, cwd) != MPORT_OK)
				goto ERROR;
			break;
		case ASSET_POSTEXEC:
			if (mport_run_asset_exec(mport, e->data, cwd, file) != MPORT_OK)
				goto ERROR;
			break;
		case ASSET_LDCONFIG:
			if (mport_ldconfig_restart(mport) != MPORT_OK) {
				goto ERROR;
			}
			break;
		case ASSET_LDCONFIG_LINUX:
			if (!is_linux_module_loaded()) {
				char kldload_buf[FILENAME_MAX];
				const char *kldload = mport_tool_path(mport->root,
				    MPORT_KLDLOAD_BIN, kldload_buf, sizeof(kldload_buf));

				if (kldload == NULL) {
					SET_ERRORX(
					    MPORT_ERR_FATAL, "%s not found", MPORT_KLDLOAD_BIN);
					goto ERROR;
				}
				/* load the linux module */
				mport_call_msg_cb(mport,
				    "Loading Linux kernel module.  To make this permanent, follow instructions in man LINUX(4)");
#if defined(__amd64__) || defined(__aarch64__)
				if (mport_xsystem(mport, "%s linux64", kldload) != MPORT_OK) {
					goto ERROR;
				}
#elif defined(__i386__)
				if (mport_xsystem(mport, "%s linux", kldload) != MPORT_OK) {
					goto ERROR;
				}
#endif
			}

			if (e->data == NULL) {
				if (mport_xsystem(mport, "/compat/linux/sbin/ldconfig") !=
				    MPORT_OK) {
					goto ERROR;
				}
			} else {
				if (mport_exec_linux_ldconfig(mport, e->data) != MPORT_OK) {
					goto ERROR;
				}
			}
			break;
		case ASSET_GLIB_SCHEMAS:
			if (mport_file_exists("/usr/local/bin/glib-compile-schemas") &&
			    mport_exec_glib_compile_schemas(
				mport, e->data == NULL ? pkg->prefix : e->data) != MPORT_OK) {
				goto ERROR;
			}
			break;
		case ASSET_INFO:
			if (e->data != NULL) {
				strlcpy(in, e->data, sizeof(in));
			} else {
				strlcpy(in, "/usr/local/share/info", sizeof(in));
			}
			char *abs_path = realpath(in, NULL);
			if (abs_path == NULL)
				goto ERROR;
			char *info_dir = dirname(abs_path);
			if (info_dir != NULL && mport_file_exists("/usr/local/bin/indexinfo") &&
			    mport_exec_indexinfo(mport, info_dir) != MPORT_OK) {
				free(abs_path);
				goto ERROR;
			}
			free(abs_path);
			break;
		case ASSET_KLD:
			/*
			 * kldxref runs chrooted into mport->root, so it takes the
			 * path inside the root, as on delete.
			 */
			if (mport_exec_kldxref(mport,
				e->data == NULL ? NULL : file + strlen(mport->root)) != MPORT_OK) {
				goto ERROR;
			}
			break;
		case ASSET_DESKTOP_FILE_UTILS:
			if (mport_file_exists("/usr/local/bin/update-desktop-database") &&
			    mport_xsystem(mport,
				"/usr/local/bin/update-desktop-database -q > /dev/null || true") !=
				MPORT_OK) {
				goto ERROR;
			}
			break;
		case ASSET_TOUCH:
			if (mport_touch(file) != MPORT_OK) {
				goto ERROR;
			}
			break;
		default:
			/* do nothing */
			break;
		}
	}

	mport_assetlist_free(alist);
	mport_pkgmeta_logevent(mport, pkg, "postexec");

	return MPORT_OK;

ERROR:
	mport_assetlist_free(alist);
	RETURN_CURRENT_ERROR;
}

static bool
is_linux_module_loaded(void)
{
	size_t len;

	if (sysctlbyname("compat.linux.osrelease", NULL, &len, NULL, 0) == -1) {
		return false;
	}

	return true;
}

static int
run_mtree(mportInstance *mport, mportBundleRead *bundle, mportPackageMeta *pkg)
{
	char file[FILENAME_MAX];
	char mtree_buf[FILENAME_MAX];
	const char *mtree_bin;
	int ret;
	pid_t pid;

	(void)snprintf(file, FILENAME_MAX, "%s/%s/%s-%s/%s", bundle->tmpdir, MPORT_STUB_INFRA_DIR,
	    pkg->name, pkg->version, MPORT_MTREE_FILE);

	if (!mport_file_exists(file))
		return (MPORT_OK);

	/* no mtree(8), as in a rescue environment: carry on without it */
	mtree_bin = mport_tool_path(NULL, MPORT_MTREE_BIN, mtree_buf, sizeof(mtree_buf));
	if (mtree_bin == NULL) {
		mport_call_msg_cb(mport, "%s not found; skipping mtree for %s-%s", MPORT_MTREE_BIN,
		    pkg->name, pkg->version);
		return (MPORT_OK);
	}

	char *const args[] = { (char *)mtree_bin, "-U", "-f", file, "-d", "-e", "-p", pkg->prefix,
		NULL };
	char *const envp[] = { NULL };

	ret = posix_spawn(&pid, mtree_bin, NULL, NULL, args, envp);

	if (ret == 0) {
		int status;
		if (waitpid(pid, &status, 0) == -1) {
			RETURN_ERRORX(MPORT_ERR_FATAL, "waitpid failed: %s", strerror(errno));
		}
		if (WIFEXITED(status)) {
			ret = WEXITSTATUS(status);
			if (ret != 0) {
				RETURN_ERRORX(
				    MPORT_ERR_FATAL, "%s returned non-zero: %i", mtree_bin, ret);
			}
		} else {
			RETURN_ERRORX(MPORT_ERR_FATAL, "%s terminated abnormally", mtree_bin);
		}
	} else {
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s returned non-zero: %i", mtree_bin, ret);
	}

	return (MPORT_OK);
}

static int
run_pkg_install(
    mportInstance *mport, mportBundleRead *bundle, mportPackageMeta *pkg, const char *mode)
{
	char file[FILENAME_MAX];
	int ret;

	(void)snprintf(file, FILENAME_MAX, "%s/%s/%s-%s/%s", bundle->tmpdir, MPORT_STUB_INFRA_DIR,
	    pkg->name, pkg->version, MPORT_INSTALL_FILE);

	if (mport_file_exists(file)) {
		if (chmod(file, 750) != 0)
			RETURN_ERRORX(MPORT_ERR_FATAL, "chmod(%s, 750): %s", file, strerror(errno));

		if ((ret = mport_xsystem(
			 mport, "PKG_PREFIX=%s %s %s %s", pkg->prefix, file, pkg->name, mode)) != 0)
			RETURN_ERRORX(MPORT_ERR_FATAL, "%s %s returned non-zero: %i",
			    MPORT_INSTALL_FILE, mode, ret);
	}

	return (MPORT_OK);
}
