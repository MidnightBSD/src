/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2015, 2022, 2023 Lucas Holt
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

#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>
#include <sha256.h>
#include <archive.h>
#include <archive_entry.h>
#include <assert.h>
#include <regex.h>
#include "mport.h"
#include "mport_private.h"

static int create_stub_db(mportInstance *, sqlite3 **, const char *);

static int drop_duplicate_assets(mportInstance *, mportAssetList *, mportPackageMeta *);
static int insert_assetlist(sqlite3 *, mportAssetList *, mportPackageMeta *, mportCreateExtras *);

static int insert_meta(mportInstance *, sqlite3 *, mportPackageMeta *, mportCreateExtras *);

static int insert_depends(sqlite3 *, mportPackageMeta *, mportCreateExtras *);
static int insert_shlibs(sqlite3 *, mportPackageMeta *);
static void warn_ldconfig_mismatch(mportInstance *, mportAssetList *, mportPackageMeta *);

static int insert_conflicts(sqlite3 *, mportPackageMeta *, mportCreateExtras *);

static int insert_categories(sqlite3 *, mportPackageMeta *);

static int insert_annotations(sqlite3 *db, mportCreateExtras *extra);

static int archive_files(mportAssetList *, mportPackageMeta *, mportCreateExtras *, const char *);

static int archive_metafiles(mportBundleWrite *, mportPackageMeta *, mportCreateExtras *);

static int archive_assetlistfiles(
    mportBundleWrite *, mportPackageMeta *, mportCreateExtras *, mportAssetList *);

static int clean_up(const char *);

static int checked_snprintf(char *, size_t, const char *, ...);

MPORT_PUBLIC_API int
mport_create_primative(mportInstance *mport, mportAssetList *assetlist, mportPackageMeta *pack,
    mportCreateExtras *extra)
{
	int error_code = MPORT_OK;
	sqlite3 *db = NULL;
	char dirtmpl[MAXPATHLEN];
	char *tmpdir;

	if ((error_code = drop_duplicate_assets(mport, assetlist, pack)) != MPORT_OK)
		return error_code;

	tmpdir = getenv("TMPDIR");
	if (tmpdir == NULL)
		tmpdir = "/tmp";

	strlcpy(dirtmpl, tmpdir, sizeof(dirtmpl));
	strlcat(dirtmpl, "/mport.XXXXXXXX", sizeof(dirtmpl));
	tmpdir = mkdtemp(dirtmpl);

	if (tmpdir == NULL) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, strerror(errno));
		return error_code;
	}

	if ((error_code = create_stub_db(mport, &db, tmpdir)) != MPORT_OK)
		goto CLEANUP;

	/*
	 * The stub database is rebuilt from scratch on every run and discarded
	 * on failure, so batch every insert into one transaction rather than
	 * paying an autocommit journal sync per asset row.
	 */
	if ((error_code = mport_db_do(db, "BEGIN TRANSACTION")) != MPORT_OK)
		goto DBFAIL;

	if ((error_code = insert_assetlist(db, assetlist, pack, extra)) != MPORT_OK)
		goto DBFAIL;
	error_code = mport_bundle_set_format(db);
	if (error_code != MPORT_OK)
		goto DBFAIL;
	warn_ldconfig_mismatch(mport, assetlist, pack);

	if ((error_code = insert_meta(mport, db, pack, extra)) != MPORT_OK)
		goto DBFAIL;

	if ((error_code = mport_db_do(db, "COMMIT TRANSACTION")) != MPORT_OK)
		goto DBFAIL;

	if (sqlite3_close(db) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto CLEANUP;
	}

	error_code = archive_files(
	    assetlist, pack, extra, tmpdir); /* cleanup will run next which is the desired action */

CLEANUP:
	clean_up(tmpdir);

	return error_code;

DBFAIL:
	/* sqlite3_exec directly so the rollback cannot clobber the error; a no-op if
	 * the transaction never began or was already committed */
	(void)sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
	/* every insert helper finalizes its statement on all paths, so close cannot
	 * return SQLITE_BUSY here; the file is removed by clean_up either way */
	(void)sqlite3_close(db);
	clean_up(tmpdir);

	return error_code;
}

static int
create_stub_db(mportInstance *mport, sqlite3 **db, const char *tmpdir)
{
	int error_code = MPORT_OK;

	char file[FILENAME_MAX];
	(void)snprintf(file, FILENAME_MAX, "%s/%s", tmpdir, MPORT_STUB_DB_FILE);
	if (sqlite3_open(file, db) != SQLITE_OK) {
		/* capture the message before closing; errmsg is invalid afterwards */
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(*db));
		sqlite3_close(*db);
		*db = NULL;
	}

	if (error_code != MPORT_OK)
		return error_code;

	/* create tables */
	error_code = mport_generate_stub_schema(mport, *db);
	if (error_code != MPORT_OK) {
		(void)sqlite3_close(*db);
		*db = NULL;
	}

	return error_code;
}

/* a file asset's install path and its position in the plist */
struct asset_key {
	/*@only@*/ char *path;
	size_t seq;
	bool dup;
};

static bool
is_file_asset(mportAssetListEntryType type)
{
	return (type == ASSET_FILE || type == ASSET_SAMPLE || type == ASSET_SHELL ||
	    type == ASSET_FILE_OWNER_MODE || type == ASSET_SAMPLE_OWNER_MODE ||
	    type == ASSET_INFO || type == ASSET_CONFIG);
}

static int
cmp_asset_key_path(const void *a, const void *b)
{
	const struct asset_key *x = a;
	const struct asset_key *y = b;
	int c = strcmp(x->path, y->path);

	if (c != 0)
		return c;
	return (x->seq > y->seq) - (x->seq < y->seq);
}

static int
cmp_asset_key_seq(const void *a, const void *b)
{
	const struct asset_key *x = a;
	const struct asset_key *y = b;

	return (x->seq > y->seq) - (x->seq < y->seq);
}

/*
 * A plist that names the same file twice (say, a port listing an rc.d script
 * that USE_RC_SUBR also adds) archives it twice and registers two assets for
 * one path, so delete trips over the second after removing the first.  Keep
 * the first entry for each install path, warn about and drop the rest.
 */
static int
drop_duplicate_assets(mportInstance *mport, mportAssetList *assetlist, mportPackageMeta *pack)
{
	mportAssetListEntry *e;
	mportAssetList kept;
	struct asset_key *keys = NULL;
	struct asset_key *grown;
	const char *cwd = pack->prefix;
	char path[FILENAME_MAX];
	size_t count = 0, capacity = 0, i;
	int error_code = MPORT_OK;

	/* STAILQ_FOREACH keeps the iterator non-null in the body; cppcheck can't
	 * model the macro. */
	/* cppcheck-suppress-begin uninitvar */
	STAILQ_FOREACH (e, assetlist, next) {
		if (e->type == ASSET_CWD)
			cwd = e->data == NULL ? pack->prefix : e->data;

		if (!is_file_asset(e->type) || e->data == NULL)
			continue;

		if (e->data[0] == '/')
			error_code = checked_snprintf(path, sizeof(path), "%s", e->data);
		else
			error_code = checked_snprintf(
			    path, sizeof(path), "%s/%s", cwd == NULL ? "" : cwd, e->data);
		if (error_code != MPORT_OK)
			goto done;

		if (count == capacity) {
			capacity = capacity == 0 ? 64 : capacity * 2;
			grown = reallocarray(keys, capacity, sizeof(*keys));
			if (grown == NULL) {
				error_code = SET_ERROR(MPORT_ERR_FATAL, "Out of memory.");
				goto done;
			}
			keys = grown;
		}

		keys[count].path = strdup(path);
		if (keys[count].path == NULL) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, "Out of memory.");
			goto done;
		}
		keys[count].seq = count;
		keys[count].dup = false;
		count++;
	}
	/* cppcheck-suppress-end uninitvar */

	if (count < 2)
		goto done;

	qsort(keys, count, sizeof(*keys), cmp_asset_key_path);
	for (i = 1; i < count; i++) {
		if (strcmp(keys[i].path, keys[i - 1].path) == 0) {
			keys[i].dup = true;
			mport_call_msg_cb(mport,
			    "Warning: %s: duplicate plist entry for %s removed", pack->name,
			    keys[i].path);
		}
	}
	qsort(keys, count, sizeof(*keys), cmp_asset_key_seq);

	/* rebuild the list without the duplicates, in plist order */
	STAILQ_INIT(&kept);
	i = 0;
	while ((e = STAILQ_FIRST(assetlist)) != NULL) {
		STAILQ_REMOVE_HEAD(assetlist, next);
		if (is_file_asset(e->type) && e->data != NULL && keys[i++].dup) {
			free(e->data);
			free(e);
			continue;
		}
		STAILQ_INSERT_TAIL(&kept, e, next);
	}
	STAILQ_CONCAT(assetlist, &kept);

done:
	for (i = 0; i < count; i++)
		free(keys[i].path);
	free(keys);

	return error_code;
}

static int
insert_assetlist(
    sqlite3 *db, mportAssetList *assetlist, mportPackageMeta *pack, mportCreateExtras *extra)
{
	mportAssetListEntry *e = NULL;
	sqlite3_stmt *stmnt = NULL;
	char sql[] =
	    "INSERT INTO assets (pkg, type, data, checksum, owner, grp, mode) VALUES (?,?,?,?,?,?,?)";
	char hash[65];
	char file[FILENAME_MAX];
	char cwd[FILENAME_MAX];
	char installed[FILENAME_MAX];
	struct stat st;
	mportShlibScan *scan = NULL;
	int error_code = MPORT_OK;

	strlcpy(cwd, extra->sourcedir, FILENAME_MAX);
	strlcat(cwd, pack->prefix, FILENAME_MAX);

	if ((scan = mport_shlib_scan_new()) == NULL)
		RETURN_CURRENT_ERROR;

	if (mport_db_prepare(db, &stmnt, sql) != MPORT_OK) {
		mport_shlib_scan_free(scan);
		RETURN_CURRENT_ERROR;
	}

	/* STAILQ_FOREACH keeps the iterator non-null in the body; cppcheck can't
	 * model the macro. */
	/* cppcheck-suppress-begin nullPointer */
	STAILQ_FOREACH (e, assetlist, next) {
		if (e->type == ASSET_COMMENT)
			continue;

		if (e->type == ASSET_CWD) {
			strlcpy(cwd, extra->sourcedir, FILENAME_MAX);
			if (e->data == NULL) {
				strlcat(cwd, pack->prefix, FILENAME_MAX);
			} else {
				strlcat(cwd, e->data, FILENAME_MAX);
			}
		}

		if (sqlite3_bind_text(stmnt, 1, pack->name, -1, SQLITE_STATIC) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}
		if (sqlite3_bind_int(stmnt, 2, e->type) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}
		if (sqlite3_bind_text(stmnt, 3, e->data, -1, SQLITE_STATIC) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}
		// 4 is computed below
		if (sqlite3_bind_text(stmnt, 5, e->owner, -1, SQLITE_STATIC) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}
		if (sqlite3_bind_text(stmnt, 6, e->group, -1, SQLITE_STATIC) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}
		if (sqlite3_bind_text(stmnt, 7, e->mode, -1, SQLITE_STATIC) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}

		if (is_file_asset(e->type)) {
			if (e->data == NULL) {
				error_code =
				    SET_ERROR(MPORT_ERR_FATAL, "File asset is missing a path");
				goto done;
			}
			/* Don't prepend cwd onto absolute file paths (this is useful for update) */
			if (e->data[0] == '/') {
				if (checked_snprintf(file, FILENAME_MAX, "%s%s", extra->sourcedir,
					e->data) != MPORT_OK) {
					error_code = mport_err_code();
					goto done;
				}
			} else {
				if (checked_snprintf(file, FILENAME_MAX, "%s/%s", cwd, e->data) !=
				    MPORT_OK) {
					error_code = mport_err_code();
					goto done;
				}
			}

			if (e->type == ASSET_SAMPLE || e->type == ASSET_SAMPLE_OWNER_MODE) {
				for (int ch = 0; ch < FILENAME_MAX; ch++) {
					if (file[ch] == '\0')
						break;
					if (file[ch] == ' ' || file[ch] == '\t')
						file[ch] = '\0';
				}
			}

			if (lstat(file, &st) != 0) {
				// if we have a backup, we can safely ignore some missing files
				if (extra->is_backup) {
					// hack: mark it as a comment, so it gets ignored later
					e->type = ASSET_COMMENT;
					goto reset;
				}
				error_code = SET_ERRORX(MPORT_ERR_FATAL, "Could not stat %s: %s",
				    file, strerror(errno));
				goto done;
			}

			if (e->type == ASSET_CONFIG &&
			    (pack->type != MPORT_TYPE_SYSTEM || !S_ISREG(st.st_mode) ||
				st.st_nlink != 1 || st.st_size > MPORT_CONFIG_MAX)) {
				error_code = SET_ERRORX(
				    MPORT_ERR_FATAL, "Invalid system configuration file %s", file);
				goto done;
			}
			if (S_ISREG(st.st_mode)) {
				if (SHA256_File(file, hash) == NULL) {
					error_code =
					    SET_ERRORX(MPORT_ERR_FATAL, "File not found: %s", file);
					goto done;
				}

				if (sqlite3_bind_text(stmnt, 4, hash, -1, SQLITE_STATIC) !=
				    SQLITE_OK) {
					error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
					goto done;
				}

				pack->flatsize += st.st_size;
			} else {
				sqlite3_bind_null(stmnt, 4);
			}

			/*
			 * Where the file lands once installed: the staged path with
			 * the stage directory removed.  The provide-path filter in
			 * the scan compares its directory with SHLIB_PROVIDE_PATHS_*.
			 */
			(void)strlcpy(
			    installed, file + strlen(extra->sourcedir), sizeof(installed));
			if (mport_shlib_scan_file(scan, file, installed) != MPORT_OK) {
				error_code = mport_err_code();
				goto done;
			}
		} else {
			if (sqlite3_bind_null(stmnt, 4) != SQLITE_OK) {
				error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
				goto done;
			}
		}

		if (sqlite3_step(stmnt) != SQLITE_DONE) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}

	reset:
		sqlite3_clear_bindings(stmnt);
		sqlite3_reset(stmnt);
	}

	/*
	 * Settle what the package provides and requires.  no_provide_shlib is
	 * set when it provides nothing; a value the caller already set
	 * (mport.create -S, for ports that bundle private libraries) stands.
	 */
	error_code = mport_shlib_scan_finish(scan, pack);
	/* cppcheck-suppress-end nullPointer */

done:
	mport_shlib_scan_free(scan);
	sqlite3_finalize(stmnt);

	return error_code;
}

/*
 * @ldconfig in the plist and the scan's provided list should agree: the
 * keyword with nothing provided under SHLIB_PROVIDE_PATHS_NATIVE usually
 * means the port sets USE_LDCONFIG for a library that went elsewhere, and
 * native libraries provided without the keyword will not be found by the
 * run-time linker until ldconfig runs.  Either is a porting mistake worth a
 * word; neither stops the package.
 */
static void
warn_ldconfig_mismatch(mportInstance *mport, mportAssetList *assetlist, mportPackageMeta *pack)
{
	mportAssetListEntry *e;
	bool has_ldconfig = false;
	bool provides_native = false;
	const char *paths = getenv("SHLIB_PROVIDE_PATHS_NATIVE");

	/* STAILQ_FOREACH keeps the iterator non-null in the body; cppcheck can't
	 * model the macro. */
	/* cppcheck-suppress-begin uninitvar */
	STAILQ_FOREACH (e, assetlist, next) {
		if (e->type == ASSET_LDCONFIG)
			has_ldconfig = true;
	}
	/* cppcheck-suppress-end uninitvar */
	tll_foreach(pack->shlibs_provided, it)
	{
		if (strchr(it->item, ':') == NULL)
			provides_native = true;
	}

	if (has_ldconfig && !provides_native && paths != NULL && paths[0] != '\0')
		mport_call_msg_cb(mport,
		    "Warning: %s: plist has @ldconfig but no shared library was found under %s",
		    pack->name, paths);
	else if (!has_ldconfig && provides_native)
		mport_call_msg_cb(mport,
		    "Warning: %s: provides shared libraries but the plist has no @ldconfig (USE_LDCONFIG)",
		    pack->name);
}

/* the lists settled by the asset walk, one row per soname */
static int
insert_shlibs(sqlite3 *db, mportPackageMeta *pack)
{
	static const char *const sql[] = {
		"INSERT INTO shlibs_provided (pkg, name) VALUES (?,?)",
		"INSERT INTO shlibs_required (pkg, name) VALUES (?,?)",
	};
	stringlist_t *lists[] = { &pack->shlibs_provided, &pack->shlibs_required };

	for (size_t i = 0; i < 2; i++) {
		sqlite3_stmt *stmnt = NULL;

		if (tll_length(*lists[i]) == 0)
			continue;
		if (mport_db_prepare(db, &stmnt, sql[i]) != MPORT_OK)
			RETURN_CURRENT_ERROR;
		tll_foreach(*lists[i], it)
		{
			if (sqlite3_bind_text(stmnt, 1, pack->name, -1, SQLITE_STATIC) !=
				SQLITE_OK ||
			    sqlite3_bind_text(stmnt, 2, it->item, -1, SQLITE_STATIC) != SQLITE_OK ||
			    sqlite3_step(stmnt) != SQLITE_DONE) {
				SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
				sqlite3_finalize(stmnt);
				RETURN_CURRENT_ERROR;
			}
			sqlite3_clear_bindings(stmnt);
			sqlite3_reset(stmnt);
		}
		sqlite3_finalize(stmnt);
	}

	return MPORT_OK;
}

static int
insert_meta(mportInstance *mport, sqlite3 *db, mportPackageMeta *pack, mportCreateExtras *extra)
{
	int error_code = MPORT_OK;

	sqlite3_stmt *stmnt = NULL;
	const char *rest = 0;
	char sql[] =
	    "INSERT INTO packages (pkg, version, origin, lang, prefix, comment, os_release, cpe, deprecated, expiration_date, no_provide_shlib, flavor, type, flatsize) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?)";

	char *os_release;

	(void)mport_set_err(MPORT_OK, NULL);
	if ((os_release = mport_get_osrelease(mport)) == NULL) {
		if (mport_err_code() != MPORT_OK)
			RETURN_CURRENT_ERROR;
		RETURN_ERROR(MPORT_ERR_FATAL, "OS Release could not be determined");
	}
	if (pack->cpe == NULL) {
		pack->cpe = malloc(1 * sizeof(char));
		pack->cpe[0] = '\0';
	}
	if (pack->deprecated == NULL) {
		pack->deprecated = malloc(1 * sizeof(char));
		pack->deprecated[0] = '\0';
	}
	if (pack->flavor == NULL) {
		pack->flavor = malloc(1 * sizeof(char));
		pack->flavor[0] = '\0';
	}

	if (sqlite3_prepare_v2(db, sql, -1, &stmnt, &rest) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_text(stmnt, 1, pack->name, -1, SQLITE_STATIC) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_text(stmnt, 2, pack->version, -1, SQLITE_STATIC) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_text(stmnt, 3, pack->origin, -1, SQLITE_STATIC) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_text(stmnt, 4, pack->lang, -1, SQLITE_STATIC) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_text(stmnt, 5, pack->prefix, -1, SQLITE_STATIC) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_text(stmnt, 6, pack->comment, -1, SQLITE_STATIC) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_text(stmnt, 7, os_release, -1, SQLITE_STATIC) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_text(stmnt, 8, pack->cpe, -1, SQLITE_STATIC) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_text(stmnt, 9, pack->deprecated, -1, SQLITE_STATIC) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_int64(stmnt, 10, pack->expiration_date) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_int(stmnt, 11, pack->no_provide_shlib) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_text(stmnt, 12, pack->flavor, -1, SQLITE_STATIC) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_int(stmnt, 13, pack->type) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}
	if (sqlite3_bind_int(stmnt, 14, pack->flatsize) != SQLITE_OK) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		goto done;
	}

	if (sqlite3_step(stmnt) != SQLITE_DONE) {
		error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
	}

done:
	sqlite3_finalize(stmnt);
	free(os_release);

	if (error_code != MPORT_OK)
		return error_code;

	if (insert_depends(db, pack, extra) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (insert_shlibs(db, pack) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (insert_conflicts(db, pack, extra) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (insert_categories(db, pack) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (insert_annotations(db, extra) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	return error_code;
}

static int
insert_categories(sqlite3 *db, mportPackageMeta *pkg)
{
	sqlite3_stmt *stmt = NULL;
	int error_code = MPORT_OK;

	int i = 0;
	assert(pkg != NULL);
	if (pkg->categories == NULL)
		return MPORT_OK;

	if (mport_db_prepare(db, &stmt, "INSERT INTO categories (pkg, category) VALUES (?,?)") !=
	    MPORT_OK)
		RETURN_CURRENT_ERROR;

	while (pkg->categories[i] != NULL) {
		if (sqlite3_bind_text(stmt, 1, pkg->name, -1, SQLITE_STATIC) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		}
		if (sqlite3_bind_text(stmt, 2, pkg->categories[i], -1, SQLITE_STATIC) !=
		    SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		}

		if (sqlite3_step(stmt) != SQLITE_DONE) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
		}
		sqlite3_clear_bindings(stmt);
		sqlite3_reset(stmt);
		i++;
	}

	sqlite3_finalize(stmt);
	return error_code;
}

/* conflict examples:
apache-1.4
viewvc-1.[12].[0-9]*
subversion-1.[0-9].[0-9]*
subversion-1.[^9].[0-9]*
p5-Moo-[01]*
p5-Moo-2.00[0-2]*
py*-ipython5
py311-django[0-9][0-9]
p5-HTTP-Server-Simple-PSGI-0.16
p5-HTTP-Server-Simple-PSGI
*/
static int
insert_conflicts(sqlite3 *db, mportPackageMeta *pack, mportCreateExtras *extra)
{
	int error_code = MPORT_OK;
	sqlite3_stmt *stmnt = NULL;
	regex_t regex;
	regmatch_t matches[3];
	char *pkg_name, *pkg_version;

	assert(extra != NULL);

	/* we're done if there are no conflicts to record. */
	if (tll_length(extra->conflicts) == 0)
		return MPORT_OK;

	if (mport_db_prepare(db, &stmnt,
		"INSERT INTO conflicts (pkg, conflict_pkg, conflict_version) VALUES (?,?,?)") !=
	    MPORT_OK)
		RETURN_CURRENT_ERROR;

	/* Compile the regex pattern */
	if (regcomp(&regex, "^([^-]+[*]?-?[^-]*)-?(.*)$", REG_EXTENDED) != 0) {
		sqlite3_finalize(stmnt);
		SET_ERROR(MPORT_ERR_FATAL, "Failed to compile regex");
		return MPORT_ERR_FATAL;
	}

	tll_foreach(extra->conflicts, s)
	{
		if (regexec(&regex, s->item, 3, matches, 0) == 0) {
			pkg_name = strndup(
			    s->item + matches[1].rm_so, matches[1].rm_eo - matches[1].rm_so);
			pkg_version = (matches[2].rm_so != -1) ?
			    strndup(
				s->item + matches[2].rm_so, matches[2].rm_eo - matches[2].rm_so) :
			    strdup("*");

			if (sqlite3_bind_text(stmnt, 1, pack->name, -1, SQLITE_STATIC) !=
				SQLITE_OK ||
			    sqlite3_bind_text(stmnt, 2, pkg_name, -1, SQLITE_STATIC) != SQLITE_OK ||
			    sqlite3_bind_text(stmnt, 3, pkg_version, -1, SQLITE_STATIC) !=
				SQLITE_OK) {
				error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
				free(pkg_name);
				free(pkg_version);
				break;
			}

			if (sqlite3_step(stmnt) != SQLITE_DONE) {
				error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
				free(pkg_name);
				free(pkg_version);
				break;
			}

			sqlite3_clear_bindings(stmnt);
			sqlite3_reset(stmnt);
			free(pkg_name);
			free(pkg_version);
		} else {
			error_code =
			    SET_ERRORX(MPORT_ERR_FATAL, "Failed to parse conflict: %s", s->item);
			break;
		}
	}

	sqlite3_finalize(stmnt);
	regfree(&regex);

	return error_code;
}

static int
insert_depends(sqlite3 *db, mportPackageMeta *pack, mportCreateExtras *extra)
{
	int error_code = MPORT_OK;
	sqlite3_stmt *stmnt = NULL;
	assert(extra != NULL);
	char **depend = extra->depends;

	/* we're done if there are no deps to record. */
	if (depend == NULL)
		return MPORT_OK;

	if (mport_db_prepare(db, &stmnt,
		"INSERT INTO depends (pkg, depend_pkgname, depend_pkgversion, depend_port) VALUES (?,?,?,?)") !=
	    MPORT_OK)
		RETURN_CURRENT_ERROR;

	/* dependencies look like this.  break'em up into port, pkgversion and pkgname
	 * perl:lang/perl5.8:>=5.8.3
	 */
	while (*depend != NULL) {
		char *port = NULL;
		char *pkgversion = NULL;

		port = strchr(*depend, ':');
		if (port == NULL) {
			error_code = SET_ERRORX(MPORT_ERR_FATAL, "Malformed depend: %s", *depend);
			goto done;
		}

		*port = '\0';
		port++;

		if (*port == 0) {
			error_code = SET_ERRORX(MPORT_ERR_FATAL, "Malformed depend: %s", *depend);
			goto done;
		}

		if (sqlite3_bind_text(stmnt, 1, pack->name, -1, SQLITE_STATIC) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}
		if (sqlite3_bind_text(stmnt, 2, *depend, -1, SQLITE_STATIC) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}

		pkgversion = index(port, ':');

		if (pkgversion != NULL) {
			*pkgversion = '\0';
			pkgversion++;
			if (sqlite3_bind_text(stmnt, 3, pkgversion, -1, SQLITE_STATIC) !=
			    SQLITE_OK) {
				error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
				goto done;
			}
		} else {
			if (sqlite3_bind_null(stmnt, 3) != SQLITE_OK) {
				error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
				goto done;
			}
		}

		if (sqlite3_bind_text(stmnt, 4, port, -1, SQLITE_STATIC) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}

		if (sqlite3_step(stmnt) != SQLITE_DONE) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			goto done;
		}

		sqlite3_clear_bindings(stmnt);
		sqlite3_reset(stmnt);
		depend++;
	}

done:
	sqlite3_finalize(stmnt);

	return error_code;
}

/*
 * Annotations travel in the stub's meta table, which has no pkg column and
 * no annotation table of its own; create_annotations() in
 * bundle_read_install_pkg.c registers every meta row under the package name.
 */
static int
insert_annotations(sqlite3 *db, mportCreateExtras *extra)
{
	sqlite3_stmt *stmt = NULL;
	int error_code = MPORT_OK;

	if (tll_length(extra->annotations) == 0)
		return MPORT_OK;

	if (mport_db_prepare(db, &stmt, "INSERT INTO meta (field, value) VALUES (?,?)") != MPORT_OK)
		RETURN_CURRENT_ERROR;

	tll_foreach(extra->annotations, s)
	{
		char *annotation_copy = strdup(s->item);
		if (annotation_copy == NULL) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, "Out of memory");
			break;
		}
		char *sep;
		char *tag;
		char *val;

		tag = annotation_copy;
		sep = strchr(tag, ':');

		if (sep == NULL) {
			free(annotation_copy);
			error_code = SET_ERRORX(
			    MPORT_ERR_WARN, "malformed annotation (missing ':'): %s", s->item);
			continue;
		}

		*sep = '\0';
		val = sep + 1;

		if (sqlite3_bind_text(stmt, 1, tag, -1, SQLITE_TRANSIENT) != SQLITE_OK ||
		    sqlite3_bind_text(stmt, 2, val, -1, SQLITE_TRANSIENT) != SQLITE_OK) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			free(annotation_copy);
			break;
		}

		if (sqlite3_step(stmt) != SQLITE_DONE) {
			error_code = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));
			free(annotation_copy);
			break;
		}

		sqlite3_clear_bindings(stmt);
		sqlite3_reset(stmt);
		free(annotation_copy);
	}

	sqlite3_finalize(stmt);
	return error_code;
}

static int
archive_files(
    mportAssetList *assetlist, mportPackageMeta *pack, mportCreateExtras *extra, const char *tmpdir)
{
	mportBundleWrite *bundle;
	char filename[FILENAME_MAX];

	bundle = mport_bundle_write_new();

	if (mport_bundle_write_init(bundle, extra->pkg_filename) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	/* First step - +CONTENTS.db ALWAYS GOES FIRST!!! */
	(void)snprintf(filename, FILENAME_MAX, "%s/%s", tmpdir, MPORT_STUB_DB_FILE);
	if (mport_bundle_write_add_file(bundle, filename, MPORT_STUB_DB_FILE))
		RETURN_CURRENT_ERROR;

	/* second step - the meta files */
	if (archive_metafiles(bundle, pack, extra) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	/* last step - the real files from the assetlist */
	if (archive_assetlistfiles(bundle, pack, extra, assetlist) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	if (mport_bundle_write_finish(bundle) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	return MPORT_OK;
}

static int
archive_metafiles(mportBundleWrite *bundle, mportPackageMeta *pack, mportCreateExtras *extra)
{
	char filename[FILENAME_MAX];
	char dir[FILENAME_MAX];

	(void)snprintf(
	    dir, FILENAME_MAX, "%s/%s-%s", MPORT_STUB_INFRA_DIR, pack->name, pack->version);

	if (extra->mtree != NULL && mport_file_exists(extra->mtree)) {
		(void)snprintf(filename, FILENAME_MAX, "%s/%s", dir, MPORT_MTREE_FILE);
		if (mport_bundle_write_add_file(bundle, extra->mtree, filename) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}

	if (extra->pkginstall != NULL && mport_file_exists(extra->pkginstall)) {
		(void)snprintf(filename, FILENAME_MAX, "%s/%s", dir, MPORT_INSTALL_FILE);
		if (mport_bundle_write_add_file(bundle, extra->pkginstall, filename) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}

	if (extra->pkgdeinstall != NULL && mport_file_exists(extra->pkgdeinstall)) {
		(void)snprintf(filename, FILENAME_MAX, "%s/%s", dir, MPORT_DEINSTALL_FILE);
		if (mport_bundle_write_add_file(bundle, extra->pkgdeinstall, filename) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}

	if (extra->pkgmessage != NULL && mport_file_exists(extra->pkgmessage)) {
		(void)snprintf(filename, FILENAME_MAX, "%s/%s", dir, MPORT_MESSAGE_FILE);
		if (mport_bundle_write_add_file(bundle, extra->pkgmessage, filename) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}

	if (extra->luapkgpreinstall != NULL && mport_file_exists(extra->luapkgpreinstall)) {
		(void)snprintf(filename, FILENAME_MAX, "%s/%s", dir, MPORT_LUA_PRE_INSTALL_FILE);
		if (mport_bundle_write_add_file(bundle, extra->luapkgpreinstall, filename) !=
		    MPORT_OK)
			RETURN_CURRENT_ERROR;
	}

	if (extra->luapkgpostinstall != NULL && mport_file_exists(extra->luapkgpostinstall)) {
		(void)snprintf(filename, FILENAME_MAX, "%s/%s", dir, MPORT_LUA_POST_INSTALL_FILE);
		if (mport_bundle_write_add_file(bundle, extra->luapkgpostinstall, filename) !=
		    MPORT_OK)
			RETURN_CURRENT_ERROR;
	}

	if (extra->luapkgpredeinstall != NULL && mport_file_exists(extra->luapkgpredeinstall)) {
		(void)snprintf(filename, FILENAME_MAX, "%s/%s", dir, MPORT_LUA_PRE_DEINSTALL_FILE);
		if (mport_bundle_write_add_file(bundle, extra->luapkgpredeinstall, filename) !=
		    MPORT_OK)
			RETURN_CURRENT_ERROR;
	}

	if (extra->luapkgpostdeinstall != NULL && mport_file_exists(extra->luapkgpostdeinstall)) {
		(void)snprintf(filename, FILENAME_MAX, "%s/%s", dir, MPORT_LUA_POST_DEINSTALL_FILE);
		if (mport_bundle_write_add_file(bundle, extra->luapkgpostdeinstall, filename) !=
		    MPORT_OK)
			RETURN_CURRENT_ERROR;
	}

	return MPORT_OK;
}

static int
archive_assetlistfiles(mportBundleWrite *bundle, mportPackageMeta *pack, mportCreateExtras *extra,
    mportAssetList *assetlist)
{
	mportAssetListEntry *e = NULL;
	char filename[FILENAME_MAX];
	char *cwd = pack->prefix;

	/* STAILQ_FOREACH keeps the iterator non-null in the body; cppcheck can't
	 * model the macro. */
	/* cppcheck-suppress-begin nullPointer */
	STAILQ_FOREACH (e, assetlist, next) {
		if (e->type == ASSET_CWD)
			cwd = e->data == NULL ? pack->prefix : e->data;

		if (!is_file_asset(e->type)) {
			continue;
		}

		/* don't prepend the cwd if the path is abs. */
		if (*(e->data) == '/') {
			if (checked_snprintf(filename, FILENAME_MAX, "%s%s", extra->sourcedir,
				e->data) != MPORT_OK)
				RETURN_CURRENT_ERROR;
		} else {
			if (checked_snprintf(filename, FILENAME_MAX, "%s/%s/%s", extra->sourcedir,
				cwd, e->data) != MPORT_OK)
				RETURN_CURRENT_ERROR;
		}

		if (e->type == ASSET_SAMPLE || e->type == ASSET_SAMPLE_OWNER_MODE) {
			// eat the second filename if it exists.
			for (int ch = 0; ch < FILENAME_MAX; ch++) {
				if (filename[ch] == '\0')
					break;
				if (filename[ch] == ' ' || filename[ch] == '\t') {
					filename[ch] = '\0';
					break;
				}
			}
		}

		if (mport_bundle_write_add_file(bundle, filename, e->data) != MPORT_OK)
			RETURN_CURRENT_ERROR;
	}
	/* cppcheck-suppress-end nullPointer */

	return MPORT_OK;
}

static int
clean_up(const char *tmpdir)
{
	if (tmpdir == NULL)
		return MPORT_OK;
	return mport_rmtree(tmpdir);
}

static int
checked_snprintf(char *buf, size_t bufsize, const char *fmt, ...)
{
	va_list ap;
	int len;

	va_start(ap, fmt);
	len = vsnprintf(buf, bufsize, fmt, ap);
	va_end(ap);

	if (len < 0 || (size_t)len >= bufsize)
		RETURN_ERROR(MPORT_ERR_FATAL, "Path is too long");

	return MPORT_OK;
}
