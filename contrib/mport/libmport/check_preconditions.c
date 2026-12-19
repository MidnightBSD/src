/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2021 Lucas Holt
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

#include <sys/types.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>

#include "mport.h"
#include "mport_private.h"

static int check_if_moved(mportInstance *, mportPackageMeta *);
static int check_if_deprecated(mportInstance *, mportPackageMeta *);
static int check_if_installed(mportInstance *mport, mportPackageMeta *);
static int check_conflicts(mportInstance *mport, mportPackageMeta *);
static int check_depends(mportInstance *mport, mportPackageMeta *);
static int check_if_older_installed(mportInstance *, mportPackageMeta *);
static int check_if_older_os(mportInstance *, mportPackageMeta *);
static int check_file_conflicts(mportInstance *, mportPackageMeta *, bool);
static int asset_owned_by_pkg(mportInstance *, mportPackageMeta *, const char *);
static int check_bundle_os(mportInstance *, mportPackageMeta *);

/* Run the checks requested by the flags given.
 *
 * Flags:
 *   MPORT_PRECHECK_MOVED      -- Fail if the package has been moved to another location
 *   MPORT_PRECHECK_DEPRECATED -- Fail if the package has been deprecated and print the expiration
 * date MPORT_PRECHECK_INSTALLED  -- Fail if the package is installed MPORT_PRECHECK_UPGRADABLE --
 * Fail if an older version is not installed MPORT_PRECHECK_CONFLICTS  -- Fail if the package has a
 * conflict MPORT_PRECHECK_DEPENDS    -- Fail if the dependencies are not resolved MPORT_PRECHECK_OS
 * -- Fail if the os version of the installed is older
 *   MPORT_PRECHECK_BUNDLE_OS  -- Fail if the package file was built for another OS release
 *                                than the target, unless mport->allowOldRelease is set
 *
 * The checks are run in the order listed above.  The first failure
 * encountered is the one reported.
 *
 * This function expects that the stub database for the given package is
 * connected.
 */
int
mport_check_preconditions(mportInstance *mport, mportPackageMeta *pack, long flags)
{
	if (flags & MPORT_PRECHECK_MOVED && check_if_moved(mport, pack) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (flags & MPORT_PRECHECK_DEPRECATED && check_if_deprecated(mport, pack) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (flags & MPORT_PRECHECK_INSTALLED && check_if_installed(mport, pack) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (flags & MPORT_PRECHECK_UPGRADEABLE && check_if_older_installed(mport, pack) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (flags & MPORT_PRECHECK_CONFLICTS && check_conflicts(mport, pack) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (flags & MPORT_PRECHECK_DEPENDS && check_depends(mport, pack) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (flags & MPORT_PRECHECK_OS && check_if_older_os(mport, pack) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (flags & MPORT_PRECHECK_BUNDLE_OS && check_bundle_os(mport, pack) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (pack->type == MPORT_TYPE_APP && (flags & MPORT_PRECHECK_PROTECTED_FILES)) {
		int systems;
		if (mport_db_count(mport->db, &systems,
			"SELECT COUNT(*) FROM packages WHERE type=%d",
			MPORT_TYPE_SYSTEM) != MPORT_OK)
			RETURN_CURRENT_ERROR;
		if (systems != 0 && check_file_conflicts(mport, pack, true) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}
	if (flags & MPORT_PRECHECK_FILE_CONFLICTS &&
	    check_file_conflicts(mport, pack, false) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	return MPORT_OK;
}

int
mport_check_mutation_type(/*@notnull@*/ mportInstance *mport,
    /*@notnull@*/ const mportPackageMeta *pack)
{
	int count;

	if (pack->type != MPORT_TYPE_APP && pack->type != MPORT_TYPE_SYSTEM)
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid package type");
	if (pack->type == MPORT_TYPE_SYSTEM && !mport->systemTransaction)
		RETURN_ERRORX(
		    MPORT_ERR_FATAL, "%s is a system package; use system-upgrade", pack->name);
	if (mport_db_count(mport->db, &count,
		"SELECT COUNT(*) FROM packages WHERE pkg=%Q AND type!=%d", pack->name,
		pack->type) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (count != 0)
		RETURN_ERRORX(
		    MPORT_ERR_FATAL, "Cannot replace %s with a different package type", pack->name);
	return MPORT_OK;
}

/*
 * The package file carries the OS release it was built on.  A package from
 * another release may link against libraries that changed symbols or
 * versions, so it is refused unless the caller opted in.  Both directions
 * are refused; the override is named for the common case.
 */
static int
check_bundle_os(mportInstance *mport, mportPackageMeta *pack)
{
	char *target;
	int cmp;

	if (mport->allowOldRelease)
		return MPORT_OK;

	if (pack->os_release == NULL || pack->os_release[0] == '\0')
		return MPORT_OK; /* old bundles carry no release; nothing to compare */

	if ((target = mport_get_osrelease(mport)) == NULL)
		return SET_ERROR(MPORT_ERR_FATAL, "Unable to determine OS release");

	cmp = mport_version_cmp(pack->os_release, target);
	if (cmp == 0) {
		free(target);
		return MPORT_OK;
	}

	SET_ERRORX(MPORT_ERR_FATAL,
	    "%s-%s was built for MidnightBSD %s, which is %s than the target release %s; "
	    "set MPORT_ALLOW_OLD_RELEASE or pass --allow-old-release to install it anyway.",
	    pack->name, pack->version, pack->os_release, cmp < 0 ? "older" : "newer", target);
	free(target);
	RETURN_CURRENT_ERROR;
}

static int
check_if_moved(mportInstance *mport, mportPackageMeta *pack)
{
	mportIndexMovedEntry **movedEntries = NULL;
	int ret = MPORT_OK;

	if (mport_moved_lookup(mport, pack->origin, &movedEntries) != MPORT_OK) {
		mport_index_moved_entry_free_vec(movedEntries);
		SET_ERROR(MPORT_ERR_FATAL, "The moved lookup failed.");
		RETURN_CURRENT_ERROR;
	}

	if (movedEntries != NULL && *movedEntries != NULL && (*movedEntries)->date[0] == '\0' &&
	    (*movedEntries)->moved_to[0] != '\0') {
		SET_ERRORX(MPORT_ERR_FATAL, "The package %s has been moved to %s", pack->name,
		    (*movedEntries)->moved_to);
		ret = mport_err_code();
	}

	mport_index_moved_entry_free_vec(movedEntries);
	return ret;
}

static int
check_if_deprecated(mportInstance *mport, mportPackageMeta *pack)
{
	mportIndexMovedEntry **movedEntries = NULL;
	int ret = MPORT_OK;

	if (mport_moved_lookup(mport, pack->origin, &movedEntries) != MPORT_OK) {
		mport_index_moved_entry_free_vec(movedEntries);
		SET_ERROR(MPORT_ERR_FATAL, "The moved lookup failed.");
		RETURN_CURRENT_ERROR;
	}

	if (movedEntries != NULL && *movedEntries != NULL && (*movedEntries)->date[0] != '\0')
		ret = SET_ERRORX(
		    MPORT_ERR_FATAL, "%s expires on %s.", pack->name, (*movedEntries)->date);

	mport_index_moved_entry_free_vec(movedEntries);
	return ret;
}

static int
check_if_installed(mportInstance *mport, mportPackageMeta *pack)
{
	sqlite3_stmt *stmt;
	const char *inst_version;
	const char *os_release;
	char *system_os_release;
	int step;

	/* check if the package is already installed */
	if (mport_db_prepare(mport->db, &stmt,
		"SELECT version, os_release FROM packages WHERE pkg=%Q", pack->name) != MPORT_OK) {
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	/* it's possible that the default package with a flavor does not have a prefix, but will
	 * appear that way during dependency calculation.
	 */
	step = sqlite3_step(stmt);
	if (step == SQLITE_DONE) {
		if (pack->flavor != NULL && !mport_starts_with(pack->flavor, pack->name)) {
			char *full_name;
			if (asprintf(&full_name, "%s-%s", pack->flavor, pack->name) == -1)
				RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory");
			if (full_name != NULL) {
				sqlite3_finalize(stmt);
				if (mport_db_prepare(mport->db, &stmt,
					"SELECT version, os_release FROM packages WHERE pkg=%Q",
					full_name) != MPORT_OK) {
					sqlite3_finalize(stmt);
					RETURN_CURRENT_ERROR;
				}
				free(full_name);
				step = sqlite3_step(stmt);
			}
		}
	}

	switch (step) {
	case SQLITE_DONE:
		/* No row found. */
		break;
	case SQLITE_ROW:
		/* Row was found */
		inst_version = sqlite3_column_text(stmt, 0);
		os_release = sqlite3_column_text(stmt, 1);
		system_os_release = (char *)mport_get_osrelease(mport);

		/* Different os release version should not be considered the same package.
		   A NULL from either source means we cannot confirm a match. */
		if (os_release == NULL || system_os_release == NULL ||
		    strcmp(os_release, system_os_release) != 0) {
			free(system_os_release);
			break;
		}
		free(system_os_release);

		SET_ERRORX(MPORT_ERR_FATAL, "%s (version %s) is already installed.", pack->name,
		    inst_version);
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	default:
		/* Some sort of sqlite error */
		SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	sqlite3_finalize(stmt);
	return MPORT_OK;
}

static int
check_conflicts(mportInstance *mport, mportPackageMeta *pack)
{
	sqlite3_stmt *stmt;
	int ret;
	const char *inst_name, *inst_version;

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT packages.pkg, packages.version FROM stub.conflicts LEFT JOIN packages ON packages.pkg GLOB stub.conflicts.conflict_pkg AND packages.version GLOB stub.conflicts.conflict_version WHERE stub.conflicts.pkg=%Q AND packages.pkg IS NOT NULL",
		pack->name) != MPORT_OK) {
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	while (1) {
		ret = sqlite3_step(stmt);

		if (ret == SQLITE_ROW) {
			inst_name = (const char *)sqlite3_column_text(stmt, 0);
			inst_version = (const char *)sqlite3_column_text(stmt, 1);

			SET_ERRORX(MPORT_ERR_FATAL, "Installed package %s-%s conflicts with %s",
			    inst_name, inst_version, pack->name);
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		} else if (ret == SQLITE_DONE) {
			/* No conflicts */
			break;
		} else {
			SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		}
	}

	sqlite3_finalize(stmt);
	return MPORT_OK;
}

static int
check_depends(mportInstance *mport, mportPackageMeta *pack)
{
	sqlite3 *db = mport->db;
	sqlite3_stmt *stmt, *lookup;
	const char *depend_pkg, *depend_version, *inst_version;
	const char *os_release;
	char *system_os_release;
	int ret;

	/* check for depends */
	if (mport_db_prepare(mport->db, &stmt,
		"SELECT depend_pkgname, depend_pkgversion FROM stub.depends WHERE pkg=%Q",
		pack->name) != MPORT_OK) {
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	/* package name on dependencies can contain the flavor prefix. native-binutils but there is
	 * no guarnatee we stored it as native-bintuils in master. check for binutils also. */
	if (mport_db_prepare(db, &lookup,
		"SELECT version, os_release, flavor, no_provide_shlib, pkg FROM packages WHERE (pkg=? or (flavor is not null and flavor != '' and pkg=substr(?, length(flavor) + 2) )) AND status='clean'") !=
	    MPORT_OK) {
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	system_os_release = (char *)mport_get_osrelease(mport);

	if (system_os_release == NULL) {
		sqlite3_finalize(stmt);
		return SET_ERROR(MPORT_ERR_FATAL, "Unable to determine OS release");
	}

	while (1) {
		ret = sqlite3_step(stmt);

		if (ret == SQLITE_ROW) {
			depend_pkg = sqlite3_column_text(stmt, 0);
			depend_version = sqlite3_column_text(stmt, 1);

			if (sqlite3_bind_text(lookup, 1, depend_pkg, -1, SQLITE_STATIC) !=
				SQLITE_OK ||
			    sqlite3_bind_text(lookup, 2, depend_pkg, -1, SQLITE_STATIC) !=
				SQLITE_OK) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
				sqlite3_finalize(lookup);
				sqlite3_finalize(stmt);

				free(system_os_release);

				RETURN_CURRENT_ERROR;
			}

			switch (sqlite3_step(lookup)) {
			case SQLITE_ROW:
				inst_version = sqlite3_column_text(lookup, 0);
				os_release = sqlite3_column_text(lookup, 1);
				int ok;

				/*
				 * A dependency from another release matters because its
				 * shared libraries may not match what this package was
				 * linked against.  One that ships no shared library
				 * (no_provide_shlib, recorded when it was built) cannot
				 * cause that, and neither can one whose every library is
				 * also provided by a current-release package, since the
				 * run-time linker finds the current copy.  Both are
				 * accepted as installed.
				 */
				if ((os_release == NULL || system_os_release == NULL ||
					strcmp(os_release, system_os_release) != 0) &&
				    sqlite3_column_int(lookup, 3) == 0 &&
				    mport_shlibs_superseded(mport,
					(const char *)sqlite3_column_text(lookup, 4),
					system_os_release) != 1) {
					SET_ERRORX(MPORT_ERR_FATAL,
					    "%s depends on %s version %s.  Version %s for MidnightBSD %s is installed.",
					    pack->name, depend_pkg,
					    depend_version == NULL ? "<any>" : depend_version,
					    inst_version, os_release);
					sqlite3_finalize(lookup);
					sqlite3_finalize(stmt);
					free(system_os_release);
					RETURN_CURRENT_ERROR;
				}

				if (depend_version == NULL)
					/* no minimum version */
					break;

				ok = mport_version_require_check(inst_version, depend_version);

				if (ok > 0) {
					SET_ERRORX(MPORT_ERR_FATAL,
					    "%s depends on %s with an invalid version requirement '%s': %s",
					    pack->name, depend_pkg, depend_version,
					    mport_err_string());
					sqlite3_finalize(lookup);
					sqlite3_finalize(stmt);
					free(system_os_release);
					RETURN_CURRENT_ERROR;
				} else if (ok == -1) {
					SET_ERRORX(MPORT_ERR_FATAL,
					    "%s depends on %s version %s.  Version %s is installed.",
					    pack->name, depend_pkg, depend_version, inst_version);
					sqlite3_finalize(lookup);
					sqlite3_finalize(stmt);
					free(system_os_release);
					RETURN_CURRENT_ERROR;
				}

				break;
			case SQLITE_DONE:
				/* this dependency isn't installed. */
				SET_ERRORX(MPORT_ERR_FATAL,
				    "%s depends on %s, which is not installed.", pack->name,
				    depend_pkg);
				sqlite3_finalize(lookup);
				sqlite3_finalize(stmt);
				free(system_os_release);
				RETURN_CURRENT_ERROR;
			default:
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
				sqlite3_finalize(lookup);
				sqlite3_finalize(stmt);
				free(system_os_release);
				RETURN_CURRENT_ERROR;
			}

			sqlite3_reset(lookup);
			sqlite3_clear_bindings(lookup);
		} else if (ret == SQLITE_DONE) {
			/* No more dependencies to check. */
			sqlite3_finalize(lookup);
			sqlite3_finalize(stmt);
			break;
		} else {
			SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			sqlite3_finalize(lookup);
			sqlite3_finalize(stmt);
			free(system_os_release);
			RETURN_CURRENT_ERROR;
		}
	}

	free(system_os_release);

	return MPORT_OK;
}

/* check to see if an older version of a package is installed. */
static int
check_if_older_installed(mportInstance *mport, mportPackageMeta *pkg)
{
	sqlite3_stmt *stmt;
	int ret;
	const char *os_release;

	os_release = mport_get_osrelease(mport);

	if (os_release == NULL)
		return SET_ERROR(MPORT_ERR_FATAL, "Unable to determine OS release");

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT os_release FROM packages WHERE pkg=%Q and ((mport_version_cmp(version, %Q) < 0 and os_release=%Q) or os_release != %Q)",
		pkg->name, pkg->version, os_release, os_release) != MPORT_OK) {
		free((char *)os_release);
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	switch (sqlite3_step(stmt)) {
	case SQLITE_ROW:
		ret = MPORT_OK;
		break;
	case SQLITE_DONE:
		ret = SET_ERRORX(MPORT_ERR_FATAL, "No older version of %s installed", pkg->name);
		break;
	default:
		ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		break;
	}

	sqlite3_finalize(stmt);
	free((char *)os_release);

	return ret;
}

static int
check_if_older_os(mportInstance *mport, mportPackageMeta *pkg)
{
	sqlite3_stmt *stmt;
	int ret;
	const char *os_release;

	os_release = mport_get_osrelease(mport);

	if (os_release == NULL)
		return SET_ERROR(MPORT_ERR_FATAL, "Unable to determine OS release");

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT os_release FROM packages WHERE pkg=%Q and mport_version_cmp(os_release, %Q) < 0",
		pkg->name, os_release) != MPORT_OK) {
		free((char *)os_release);
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	switch (sqlite3_step(stmt)) {
	case SQLITE_ROW:
		ret = MPORT_OK;
		break;
	case SQLITE_DONE:
		ret = SET_ERRORX(
		    MPORT_ERR_FATAL, "No older os release version of %s installed", pkg->name);
		break;
	default:
		ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		break;
	}

	sqlite3_finalize(stmt);
	free((char *)os_release);

	return ret;
}

/*
 * Return 1 when path is already recorded as an asset of pack in the master
 * database, 0 when it is not, and -1 on error.  The same package name can be
 * registered more than once (a copy installed under a different os_release is
 * treated as a distinct package by check_if_installed()), so a file owned by
 * pack itself is replaced by this install rather than being a conflict.
 */
static int
asset_owned_by_pkg(mportInstance *mport, mportPackageMeta *pack, const char *path)
{
	sqlite3_stmt *stmt = NULL;
	int ret;

	if (mport_db_prepare(mport->db, &stmt, "SELECT 1 FROM assets WHERE data=%Q AND pkg=%Q",
		path, pack->name) != MPORT_OK) {
		sqlite3_finalize(stmt);
		return -1;
	}

	switch (sqlite3_step(stmt)) {
	case SQLITE_ROW:
		ret = 1;
		break;
	case SQLITE_DONE:
		ret = 0;
		break;
	default:
		SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		ret = -1;
		break;
	}

	sqlite3_finalize(stmt);
	return ret;
}

static int
check_file_conflicts(mportInstance *mport, mportPackageMeta *pack, bool system_only)
{
	sqlite3_stmt *stmt, *lookup;
	int ret;
	mportAssetListEntryType type;
	const char *data;
	char cwd[FILENAME_MAX];
	char masterpath[FILENAME_MAX];
	char fullpath[FILENAME_MAX];
	char datastr[FILENAME_MAX];
	struct stat st;

	strlcpy(cwd, pack->prefix, sizeof(cwd));

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT type, data FROM stub.assets WHERE pkg=%Q ORDER BY rowid",
		pack->name) != MPORT_OK) {
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	if (mport_db_prepare(mport->db, &lookup,
		"SELECT a.pkg FROM assets a LEFT JOIN packages p ON p.pkg=a.pkg WHERE a.data=? "
		"AND a.pkg!=? AND (%d=0 OR p.type=%d)",
		system_only, MPORT_TYPE_SYSTEM) != MPORT_OK) {
		sqlite3_finalize(stmt);
		sqlite3_finalize(lookup);
		RETURN_CURRENT_ERROR;
	}

	while (1) {
		ret = sqlite3_step(stmt);

		if (ret == SQLITE_DONE)
			break;

		if (ret != SQLITE_ROW) {
			SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			sqlite3_finalize(lookup);
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		}

		type = (mportAssetListEntryType)sqlite3_column_int(stmt, 0);
		data = sqlite3_column_text(stmt, 1);

		if (type == ASSET_CWD) {
			if (data != NULL)
				strlcpy(cwd, data, sizeof(cwd));
			else
				strlcpy(cwd, pack->prefix, sizeof(cwd));
			continue;
		}

		switch (type) {
		case ASSET_FILE_OWNER_MODE:
		case ASSET_FILE:
		case ASSET_SHELL:
		case ASSET_SAMPLE:
		case ASSET_INFO:
		case ASSET_SAMPLE_OWNER_MODE:
		case ASSET_CONFIG:
			break;
		default:
			continue;
		}

		if (data == NULL)
			continue;

		strlcpy(datastr, data, sizeof(datastr));
		if (type == ASSET_SAMPLE || type == ASSET_SAMPLE_OWNER_MODE) {
			/* sample entries may have a destination separated by whitespace; use only
			 * the source */
			char *sp = datastr;
			while (*sp != '\0' && *sp != ' ' && *sp != '\t')
				sp++;
			*sp = '\0';
		}

		if (type == ASSET_CONFIG || system_only) {
			if (mport_config_path(cwd, datastr, masterpath, sizeof(masterpath)) !=
			    MPORT_OK) {
				sqlite3_finalize(lookup);
				sqlite3_finalize(stmt);
				RETURN_CURRENT_ERROR;
			}
		} else if (datastr[0] == '/')
			strlcpy(masterpath, datastr, sizeof(masterpath));
		else
			snprintf(masterpath, sizeof(masterpath), "%s/%s", cwd, datastr);

		snprintf(fullpath, sizeof(fullpath), "%s%s", mport->root, masterpath);

		if (!system_only && (lstat(fullpath, &st) != 0 || S_ISDIR(st.st_mode)))
			continue;

		sqlite3_reset(lookup);
		sqlite3_clear_bindings(lookup);

		if (sqlite3_bind_text(lookup, 1, masterpath, -1, SQLITE_TRANSIENT) != SQLITE_OK ||
		    sqlite3_bind_text(lookup, 2, pack->name, -1, SQLITE_STATIC) != SQLITE_OK) {
			SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			sqlite3_finalize(lookup);
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		}

		int lret = sqlite3_step(lookup);
		if (lret == SQLITE_ROW) {
			const char *owner = sqlite3_column_text(lookup, 0);
			if (system_only)
				SET_ERRORX(MPORT_ERR_FATAL, "%s is owned by system package %s",
				    fullpath, owner);
			else
				SET_ERRORX(MPORT_ERR_FATAL,
				    "%s is owned by %s; use -f to overwrite.", fullpath, owner);
			sqlite3_finalize(lookup);
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		} else if (lret == SQLITE_DONE) {
			if (system_only || type == ASSET_CONFIG)
				continue;
			int owned = asset_owned_by_pkg(mport, pack, masterpath);

			if (owned < 0) {
				sqlite3_finalize(lookup);
				sqlite3_finalize(stmt);
				RETURN_CURRENT_ERROR;
			}

			/* the file belongs to this package already; it is replaced, not
			 * conflicted */
			if (owned == 1)
				continue;

			SET_ERRORX(MPORT_ERR_FATAL,
			    "%s already exists but is not managed by mport; use -f to overwrite.",
			    fullpath);
			sqlite3_finalize(lookup);
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		} else {
			SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			sqlite3_finalize(lookup);
			sqlite3_finalize(stmt);
			RETURN_CURRENT_ERROR;
		}
	}

	sqlite3_finalize(lookup);
	sqlite3_finalize(stmt);
	return MPORT_OK;
}
