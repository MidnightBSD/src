/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2021 Lucas Holt
 * Copyright (c) 2009 Chris Reinhardt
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
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>

static int installed_version(/*@notnull@*/ mportInstance *, /*@notnull@*/ mportPackageMeta *,
    /*@out@*/ char **);
static int make_backup_bundle(mportInstance *, mportPackageMeta *, char *);
static int install_backup_bundle(mportInstance *, char *);
static int detach_update_stub_for_backup(
    /*@notnull@*/ mportInstance *, /*@notnull@*/ mportBundleRead *);
static int build_create_extras(mportInstance *, mportPackageMeta *, char *, mportCreateExtras **);
static int build_create_extras_copy_metafiles(const mportPackageMeta *, mportCreateExtras *);
static int build_create_extras_depends(mportInstance *, mportPackageMeta *, mportCreateExtras *);

int
mport_bundle_read_update_pkg(mportInstance *mport, mportBundleRead *bundle, mportPackageMeta *pkg)
{
	char tmpfile2[] = _PATH_TMP "mport.XXXXXXXX";
	char *prev_version = NULL;
	int fd;

	if (mport->systemTransaction) {
		mportPackageMeta **old = NULL;
		int result = mport_pkgmeta_search_master(mport, &old, "pkg=%Q", pkg->name);
		if (result != MPORT_OK)
			RETURN_CURRENT_ERROR;
		if (old == NULL || old[0] == NULL) {
			mport_pkgmeta_vec_free(old);
			RETURN_ERRORX(MPORT_ERR_FATAL, "System package is no longer installed: %s",
			    pkg->name);
		}
		old[0]->action = MPORT_ACTION_UPDATE;
		pkg->action = MPORT_ACTION_UPDATE;
		pkg->automatic = old[0]->automatic;
		result = mport_delete_primative(mport, old[0], 1);
		if (result == MPORT_OK)
			result = mport_bundle_read_install_pkg(mport, bundle, pkg, old[0]->version);
		mport_pkgmeta_vec_free(old);
		return result;
	}

	mport_pkgmeta_logevent(mport, pkg, "Begining update");

	/* the installed version, for the new package's upgrade messages */
	if (installed_version(mport, pkg, &prev_version) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	if ((fd = mkstemp(tmpfile2)) == -1) {
		free(prev_version);
		RETURN_ERRORX(MPORT_ERR_FATAL, "Couldn't make tmp file: %s", strerror(errno));
	}

	close(fd);

	if (make_backup_bundle(mport, pkg, tmpfile2) != MPORT_OK) {
		// attempt to clear the temp file
		(void)mport_rmtree(tmpfile2);
		free(prev_version);
		RETURN_CURRENT_ERROR;
	}

	pkg->action = MPORT_ACTION_UPDATE;
	if (mport_delete_primative(mport, pkg, 1) != MPORT_OK) {
		int err = mport_err_code();

		(void)mport_rmtree(tmpfile2);
		free(prev_version);
		return (err);
	}

	if (mport_bundle_read_install_pkg(mport, bundle, pkg, prev_version) != MPORT_OK) {
		free(prev_version);
		if (detach_update_stub_for_backup(mport, bundle) != MPORT_OK) {
			int err = mport_err_code();

			mport_call_msg_cb(
			    mport, "Error preparing to restore backup package %s", pkg->name);
			(void)mport_rmtree(tmpfile2);
			return (err);
		}
		if (install_backup_bundle(mport, tmpfile2) == MPORT_OK) {
			(void)mport_rmtree(tmpfile2);
		} else {
			mport_call_msg_cb(mport, "Error restoring backup package %s", pkg->name);
		}
		RETURN_CURRENT_ERROR;
	}

	free(prev_version);

	/* if we can't delete the tmpfile, just move on. */
	(void)mport_rmtree(tmpfile2);

	return (MPORT_OK);
}

/*
 * Copy the registered version of pkg into *version_p, or set it to NULL when
 * pkg is not installed.
 */
static int
installed_version(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ mportPackageMeta *pkg,
    /*@out@*/ char **version_p)
{
	mportPackageMeta **installed = NULL;

	*version_p = NULL;

	if (mport_pkgmeta_search_master(mport, &installed, "pkg=%Q", pkg->name) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	if (installed != NULL && installed[0] != NULL && installed[0]->version != NULL &&
	    (*version_p = strdup(installed[0]->version)) == NULL) {
		mport_pkgmeta_vec_free(installed);
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
	}

	mport_pkgmeta_vec_free(installed);

	return (MPORT_OK);
}

static int
detach_update_stub_for_backup(/*@notnull@*/ mportInstance *mport,
    /*@notnull@*/ mportBundleRead *bundle)
{
	if (!bundle->stub_attached)
		return (MPORT_OK);

	if (mport_detach_stub_db(mport->db) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	bundle->stub_attached = 0;

	return (MPORT_OK);
}

static int
make_backup_bundle(mportInstance *mport, mportPackageMeta *pkg, char *tempfile)
{
	mportAssetList *alist = NULL;
	mportCreateExtras *extra = NULL;
	int ret;

	if (mport_asset_get_assetlist(mport, pkg, &alist) != MPORT_OK) {
		mport_assetlist_free(alist);
		RETURN_CURRENT_ERROR;
	}

	if (build_create_extras(mport, pkg, tempfile, &extra) != MPORT_OK) {
		mport_assetlist_free(alist);
		mport_createextras_free(extra);
		RETURN_CURRENT_ERROR;
	}

	extra->is_backup = true;

	ret = mport_create_primative(mport, alist, pkg, extra);

	mport_assetlist_free(alist);
	mport_createextras_free(extra);

	return (ret);
}

static int
install_backup_bundle(mportInstance *mport, char *filename)
{
	/* at some point we might want to look into making this more forceful, but
	 * this will do for the moment.  Wrap in a function for this future. */

	return mport_install_primative(mport, filename, NULL, 0);
}

static int
build_create_extras(
    mportInstance *mport, mportPackageMeta *pkg, char *tempfile, mportCreateExtras **extra_p)
{
	mportCreateExtras *extra;

	extra = mport_createextras_new();
	if (extra == NULL) {
		*extra_p = NULL;
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
	}
	*extra_p = extra;

	strlcpy(extra->pkg_filename, tempfile, FILENAME_MAX);
	extra->sourcedir[0] = '\0';

	if (build_create_extras_depends(mport, pkg, extra) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	if (build_create_extras_copy_metafiles(pkg, extra) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	extra->is_backup = false;

	return MPORT_OK;
}

static int
build_create_extras_copy_metafiles(const mportPackageMeta *pkg, mportCreateExtras *extra)
{
	char file[FILENAME_MAX];

	if (snprintf(file, FILENAME_MAX, "%s/%s-%s/%s", MPORT_INST_INFRA_DIR, pkg->name,
		pkg->version, MPORT_MTREE_FILE) < 0)
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");

	if (mport_file_exists(file)) {
		if ((extra->mtree = strdup(file)) == NULL)
			RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
	}

	if (snprintf(file, FILENAME_MAX, "%s/%s-%s/%s", MPORT_INST_INFRA_DIR, pkg->name,
		pkg->version, MPORT_INSTALL_FILE) < 0)
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");

	if (mport_file_exists(file)) {
		if ((extra->pkginstall = strdup(file)) == NULL)
			RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
	}

	if (snprintf(file, FILENAME_MAX, "%s/%s-%s/%s", MPORT_INST_INFRA_DIR, pkg->name,
		pkg->version, MPORT_DEINSTALL_FILE) < 0)
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");

	if (mport_file_exists(file)) {
		if ((extra->pkgdeinstall = strdup(file)) == NULL)
			RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
	}

	if (snprintf(file, FILENAME_MAX, "%s/%s-%s/%s", MPORT_INST_INFRA_DIR, pkg->name,
		pkg->version, MPORT_MESSAGE_FILE) < 0)
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");

	if (mport_file_exists(file)) {
		if ((extra->pkgmessage = strdup(file)) == NULL)
			RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
	}

	return 0;
}

static int
build_create_extras_depends(mportInstance *mport, mportPackageMeta *pkg, mportCreateExtras *extra)
{
	int count, ret, i;
	sqlite3_stmt *stmt;
	char *entry;

	if (mport_db_prepare(mport->db, &stmt, "SELECT COUNT(*) FROM depends WHERE pkg=%Q",
		pkg->name) != MPORT_OK) {
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	ret = sqlite3_step(stmt);

	switch (ret) {
	case SQLITE_ROW:
		count = sqlite3_column_int(stmt, 0);
		sqlite3_finalize(stmt);
		break;
	case SQLITE_DONE:
		sqlite3_finalize(stmt);
		RETURN_ERROR(MPORT_ERR_FATAL, "SQLite returned no rows for a COUNT(*) select.");
	default:
		sqlite3_finalize(stmt);
		RETURN_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
	}

	if ((extra->depends = (char **)calloc(count + 1, sizeof(char *))) == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
	extra->depends_count = count;

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT depend_pkgname, depend_pkgversion, depend_port FROM depends WHERE pkg=%Q",
		pkg->name) != MPORT_OK) {
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	i = 0;
	while (1) {
		ret = sqlite3_step(stmt);

		if (ret == SQLITE_ROW) {
			/* depends was sized from a separate COUNT query; if a
			   concurrent insert added rows, stop rather than write past
			   the allocation. */
			if (i >= count)
				break;
			if (asprintf(&entry, "%s:%s:%s", sqlite3_column_text(stmt, 0),
				sqlite3_column_text(stmt, 2), sqlite3_column_text(stmt, 1)) == -1) {
				sqlite3_finalize(stmt);
				RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
			}

			extra->depends[i] = entry;
			i++;
		} else if (ret == SQLITE_DONE) {
			extra->depends[i] = NULL;
			break;
		} else {
			sqlite3_finalize(stmt);
			RETURN_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		}
	}

	sqlite3_finalize(stmt);

	return (MPORT_OK);
}
