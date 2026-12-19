/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2023 Lucas Holt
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

#include "mport.h"
#include "mport_private.h"

#include <sys/types.h>
#include <sys/stat.h>
#include <time.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <stddef.h>

static int index_is_recentish(void);

static int index_last_checked_recentish(mportInstance *);

static int index_update_last_checked(mportInstance *);

static int lookup_alias(mportInstance *, const char *, char **);
static int lookup_alias_inverse(mportInstance *, const char *, char **);
static int compact_default_version(const char *, char *, size_t);
static int build_default_pkgname(const char *, const char *, const char *, char **);

static int attach_index_db(sqlite3 *db);

static void populate_row(sqlite3_stmt *stmt, mportIndexEntry *e);

char *
mport_index_file_path(void)
{
	char *envIndexFile = getenv("PKG_DB");

	if (envIndexFile == NULL || strlen(envIndexFile) == 0) {
		if (!mport_file_exists(MPORT_INDEX_FILE) &&
		    mport_file_exists(MPORT_INSTALL_MEDIA_INDEX_FILE)) {
			/* copy install media index to local as a starting point. */
			mport_copy_file(MPORT_INSTALL_MEDIA_INDEX_FILE, MPORT_INDEX_FILE);
		}

		return MPORT_INDEX_FILE;
	}

	/*
	 * Reject any ".." components in the path.  This is a security
	 * measure to prevent directory traversal attacks.
	 */
	char *dotDot = strstr(envIndexFile, "..");
	if (dotDot != NULL) {
		SET_ERROR(
		    MPORT_ERR_WARN, "Relative path is not allowed in PKG_DB environment variable");
		return MPORT_INDEX_FILE;
	}

	return envIndexFile;
}

/*
 * Loads the index database.  The index contains a list of bundles that are
 * available for download, a list of aliases (apache is aliased to apache22 for
 * example), and a list of mirrors.
 *
 * This function will use the current local index if it is present and younger
 * than the max index age.  Otherwise, it will download the index.  If any
 * index is present, the mirror list will be used; otherwise the bootstrap
 * url will be used.
 */
MPORT_PUBLIC_API int
mport_index_load(mportInstance *mport)
{
	char *indexFile = mport_index_file_path();
	bool noIndex = mport->noIndex; /* must come after index file path call */

	char *autoupdate = mport_setting_get(mport, MPORT_SETTING_REPO_AUTOUPDATE);
	if (autoupdate == NULL) {
		autoupdate = mport_setting_get(mport, MPORT_SETTING_REPO_AUTOUPDATE_LEGACY);
	}
	if (autoupdate != NULL &&
	    (strcmp("FALSE", autoupdate) == 0 || strcmp("false", autoupdate) == 0 ||
		strcmp("NO", autoupdate) == 0 || strcmp("no", autoupdate) == 0)) {
		noIndex = true;
	}
	if (autoupdate != NULL)
		free(autoupdate);

	if (mport_file_exists(indexFile)) {
		if (attach_index_db(mport->db) != MPORT_OK) {
			RETURN_CURRENT_ERROR;
		}

		mport->flags |= MPORT_INST_HAVE_INDEX;

		if (!index_is_recentish() && !noIndex && access(indexFile, W_OK) == 0) {
			if (index_last_checked_recentish(mport))
				return (MPORT_OK);

			return mport_index_get(mport);
		}
	} else {
		if (mport_fetch_bootstrap_index(mport) != MPORT_OK) {
			RETURN_CURRENT_ERROR;
		}

		if (!mport_file_exists(indexFile)) {
			RETURN_ERROR(MPORT_ERR_FATAL, "Index file could not be extracted");
		}

		if (attach_index_db(mport->db) != MPORT_OK) {
			RETURN_CURRENT_ERROR;
		}

		mport->flags |= MPORT_INST_HAVE_INDEX;
		if (index_update_last_checked(mport) != MPORT_OK) {
			RETURN_CURRENT_ERROR;
		}
	}

	return (MPORT_OK);
}

static int
attach_index_db(sqlite3 *db)
{
	char *indexFile = mport_index_file_path();

	if (mport_db_do(db, "ATTACH %Q AS idx", indexFile) != MPORT_OK) {
		RETURN_CURRENT_ERROR;
	}

	return (MPORT_OK);
}

/**
 * mport_index_load is typically preferred.  This function is only used to force
 * a download of the index manually by the user.
 */
MPORT_PUBLIC_API int
mport_index_get(mportInstance *mport)
{

	if (mport == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "mport not initialized");
	}

	if (!(mport->flags & MPORT_INST_HAVE_INDEX)) {
		if (mport_fetch_bootstrap_index(mport) != MPORT_OK) {
			RETURN_CURRENT_ERROR;
		}
	} else {
		if (mport_fetch_index(mport) != MPORT_OK) {
			SET_ERROR(
			    MPORT_ERR_WARN, "Could not fetch updated index; previous index used.");
			RETURN_CURRENT_ERROR;
		}
	}

	/* if we were already attached, reconnect refreshed index. */
	if (mport->flags & MPORT_INST_HAVE_INDEX) {
		if (mport_db_do(mport->db, "DETACH idx") != MPORT_OK) {
			RETURN_CURRENT_ERROR;
		}

		mport->flags &= ~MPORT_INST_HAVE_INDEX;

		if (attach_index_db(mport->db) != MPORT_OK) {
			RETURN_CURRENT_ERROR;
		}

		mport->flags |= MPORT_INST_HAVE_INDEX;
	}

	if (index_update_last_checked(mport) != MPORT_OK) {
		RETURN_CURRENT_ERROR;
	}

	return (MPORT_OK);
}

/**
 * @brief Check if a package needs to be updated based on the index.
 *
 * This function compares the version of the given package against the versions
 * available in the index. It also checks OS compatibility if versions match.
 *
 * @param mport Pointer to the mportInstance. Must not be NULL.
 * @param pack Pointer to the mportPackageMeta containing package information. Must not be NULL.
 * @return int Returns 1 if an update is available or if the current version is compatible
 *             with the system, 2 if matched on origin, 0 otherwise.
 */
MPORT_PUBLIC_API int
mport_index_check(mportInstance *mport, mportPackageMeta *pack)
{
	mportIndexEntry **indexEntries = NULL, **indexEntries_orig = NULL;
	char *default_pkgname = NULL;
	int ret = 0;
	bool used_origin = false;

	if (mport == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "mport not initialized");
	}

	if (pack == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "pack not defined");

	if (mport_index_resolve_default_pkgname(mport, pack->name, &default_pkgname) != MPORT_OK) {
		SET_ERRORX(MPORT_ERR_WARN, "Error resolving default package for %s", pack->name);
		return 0;
	}
	if (default_pkgname != NULL) {
		free(default_pkgname);
		return 2;
	}

	if (mport_index_lookup_pkgname(mport, pack->name, &indexEntries_orig) != MPORT_OK) {
		SET_ERRORX(MPORT_ERR_WARN, "Error Looking up package name %s", pack->name);
	}

	if (indexEntries_orig == NULL || *indexEntries_orig == NULL) {
		// not found in the index.  Could be a version upgrade like py38->py39
		if (indexEntries_orig != NULL) {
			mport_index_entry_free_vec(indexEntries_orig);
			indexEntries_orig = NULL;
		}
		if (mport_index_lookup_pkgname(mport, pack->origin, &indexEntries_orig) !=
		    MPORT_OK) {
			SET_ERRORX(
			    MPORT_ERR_WARN, "Error Looking up package origin %s", pack->origin);
			return (0);
		}
		used_origin = true;
	}

	if (indexEntries_orig != NULL) {
		indexEntries = indexEntries_orig;
		while (*indexEntries != NULL) {
			int osflag = mport_check_preconditions(mport, pack, MPORT_PRECHECK_OS);
			// if the package was built for an older os, update it.  if the package
			// version is less than the index version, update it. if the origin had to
			// be matched, and the package name does not match the index, update it.
			// (py38->py39)
			if ((*indexEntries)->version != NULL && pack->version != NULL &&
			    (mport_version_cmp(pack->version, (*indexEntries)->version) < 0 ||
				(mport_version_cmp(pack->version, (*indexEntries)->version) == 0 &&
				    osflag == MPORT_OK) ||
				(used_origin &&
				    strcmp(pack->name, (*indexEntries)->pkgname) != 0))) {
				ret = used_origin ? 2 : 1;
				break;
			}
			indexEntries++;
		}
		mport_index_entry_free_vec(indexEntries_orig);
		indexEntries_orig = NULL;
	}

	return (ret);
}

/* return 1 if the index is younger than the max age, 0 otherwise */
static int
index_is_recentish(void)
{
	struct stat st;

	if (stat(mport_index_file_path(), &st) != 0) {
		return 0;
	}

	if ((st.st_birthtime + MPORT_MAX_INDEX_AGE) < mport_get_time()) {
		return 0;
	}

	return 1;
}

static int
index_last_checked_recentish(mportInstance *mport)
{
	char *recent;
	int ret;

	recent = mport_setting_get(mport, MPORT_SETTING_INDEX_LAST_CHECKED);
	if (recent && mport_get_time() < atoi(recent) + MPORT_DAY) {
		ret = 1;
	} else {
		ret = 0;
	}

	free(recent);

	return ret;
}

static int
index_update_last_checked(mportInstance *mport)
{
	char *utime;
	int ret;

	if (asprintf(&utime, "%jd", (intmax_t)mport_get_time()) == -1)
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory");
	ret = mport_setting_set(mport, MPORT_SETTING_INDEX_LAST_CHECKED, utime);
	free(utime);

	return ret;
}

/*
 * Fills the string vector with the list of the mirrors for the current
 * country.
 */
int
mport_index_get_mirror_list(mportInstance *mport, char ***list_p, int *list_size)
{
	char **list;
	int ret, i;
	int len;
	sqlite3_stmt *stmt;
	char *mirror_region_setting;
	const char *mirror_region;

	/* mirror_region_setting owns heap memory; mirror_region may instead
	   point at the "us" literal, so keep them separate for freeing. */
	mirror_region_setting = mport_setting_get(mport, MPORT_SETTING_MIRROR_REGION);
	mirror_region = (mirror_region_setting != NULL) ? mirror_region_setting : "us";

	/* XXX the country is hard coded until a configuration system is created */
	if (mport_db_count(mport->db, &len, "SELECT COUNT(*) FROM idx.mirrors WHERE country=%Q",
		mirror_region) != MPORT_OK) {
		free(mirror_region_setting);
		RETURN_CURRENT_ERROR;
	}

	*list_size = len;
	list = calloc((size_t)len + 1, sizeof(char *));
	if (list == NULL) {
		free(mirror_region_setting);
		*list_p = NULL;
		RETURN_ERROR(MPORT_ERR_FATAL, "Couldn't allocate mirror list.");
	}
	*list_p = list;
	i = 0;

	if (mport_db_prepare(mport->db, &stmt, "SELECT mirror FROM idx.mirrors WHERE country=%Q",
		mirror_region) != MPORT_OK) {
		free(mirror_region_setting);
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	free(mirror_region_setting);
	mirror_region_setting = NULL;
	mirror_region = NULL;

	while (1) {
		ret = sqlite3_step(stmt);

		if (ret == SQLITE_ROW) {
			const char *mirror = (const char *)sqlite3_column_text(stmt, 0);

			/* Skip NULL or empty mirror URLs: they cannot be
			 * fetched from and would only relocate the crash into
			 * the URL-parsing consumer.
			 */
			if (mirror == NULL || mirror[0] == '\0')
				continue;

			list[i] = strdup(mirror);

			if (list[i] == NULL) {
				sqlite3_finalize(stmt);
				RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
			}

			i++;
		} else if (ret == SQLITE_DONE) {
			list[i] = NULL;
			*list_size = i;
			break;
		} else {
			list[i] = NULL;
			sqlite3_finalize(stmt);
			RETURN_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		}
	}

	sqlite3_finalize(stmt);
	return MPORT_OK;
}

MPORT_PUBLIC_API int
mport_index_print_mirror_list(mportInstance *mport)
{

	int ret;
	sqlite3_stmt *stmt;

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT country, mirror FROM idx.mirrors ORDER BY country") != MPORT_OK) {
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	mport_call_msg_cb(mport, "Country\tURL\n");
	while (1) {
		ret = sqlite3_step(stmt);

		if (ret == SQLITE_ROW) {
			mport_call_msg_cb(mport, "%s\t%s\n", sqlite3_column_text(stmt, 0),
			    sqlite3_column_text(stmt, 1));
		} else if (ret == SQLITE_DONE) {
			break;
		} else {
			sqlite3_finalize(stmt);
			RETURN_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		}
	}

	sqlite3_finalize(stmt);
	return MPORT_OK;
}

/* Stream application metadata without allocating a vector of the entire index. */
MPORT_PUBLIC_API int
mport_index_print_catalog(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ FILE *out)
{
	sqlite3_stmt *stmt = NULL;
	int categories, step, ret = MPORT_OK;

	if (mport == NULL || out == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid catalog arguments");
	MPORT_CHECK_FOR_INDEX(mport, "mport_index_print_catalog()")

	/* Older repositories have no category table. */
	if (mport_db_count(mport->db, &categories,
		"SELECT count(*) FROM idx.sqlite_master "
		"WHERE type='table' AND name='package_categories'") != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (mport_db_prepare(mport->db, &stmt,
		"SELECT p.pkg, p.version, coalesce(nullif(p.comment,''),p.pkg), %s "
		"FROM idx.packages AS p %s WHERE p.type=0 ORDER BY 1,2,4",
		categories ? "coalesce(nullif(c.category,''),'-')" : "'-'",
		categories ? "LEFT JOIN idx.package_categories AS c "
			     "ON c.pkg=p.pkg AND c.version=p.version" :
			     "") != MPORT_OK)
		RETURN_CURRENT_ERROR;

	while ((step = sqlite3_step(stmt)) == SQLITE_ROW) {
		for (int col = 0; col < 4; col++) {
			/*@observer@*/ const unsigned char *field = sqlite3_column_text(stmt, col);
			if (field == NULL) {
				ret = SET_ERROR(MPORT_ERR_FATAL, "Invalid catalog field");
				goto done;
			}
			int len = sqlite3_column_bytes(stmt, col);
			for (int i = 0; i < len; i++) {
				unsigned char ch = field[i];
				if (ch < ' ' || ch == 127) {
					if (col != 2) {
						ret = SET_ERROR(
						    MPORT_ERR_FATAL, "Invalid catalog identifier");
						goto done;
					}
					ch = ' ';
				}
				if (fputc(ch, out) == EOF)
					goto write_error;
			}
			if (fputc(col == 3 ? '\n' : '\t', out) == EOF)
				goto write_error;
		}
	}
	if (step != SQLITE_DONE)
		ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
	else if (fflush(out) == EOF)
		goto write_error;
	goto done;

write_error:
	ret = SET_ERROR(MPORT_ERR_FATAL, "Cannot write package catalog");
done:
	sqlite3_finalize(stmt);
	return ret;
}

MPORT_PUBLIC_API int
mport_index_mirror_list(mportInstance *mport, mportMirrorEntry ***entry_vec)
{

	sqlite3_stmt *stmt;
	int count;
	mportMirrorEntry **e = NULL;
	int ret = MPORT_OK;
	int i = 0;

	if (mport == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "mport not initialized");
	}

	MPORT_CHECK_FOR_INDEX(mport, "mport_index_mirror_list()")

	if (mport_db_count(mport->db, &count, "SELECT count(*) FROM idx.mirrors") != MPORT_OK) {
		RETURN_CURRENT_ERROR;
	}

	e = (mportMirrorEntry **)calloc((size_t)count + 1, sizeof(mportMirrorEntry *));
	if (e == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "Could not allocate memory for mirror entries");
	}
	*entry_vec = e;

	if (count == 0) {
		return ret;
	}

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT country, mirror FROM idx.mirrors ORDER BY country") != MPORT_OK) {
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	while (1) {
		ret = sqlite3_step(stmt);

		if (ret == SQLITE_ROW) {
			if ((e[i] = (mportMirrorEntry *)calloc(1, sizeof(mportMirrorEntry))) ==
			    NULL) {
				ret = MPORT_ERR_FATAL;
				goto DONE;
			}

			const unsigned char *country = sqlite3_column_text(stmt, 0);
			const unsigned char *url = sqlite3_column_text(stmt, 1);
			/* Downloaded index columns are nullable; calloc left the
			   fields as empty strings, so only copy non-NULL values. */
			if (country != NULL)
				strlcpy(
				    e[i]->country, (const char *)country, sizeof(e[i]->country));
			if (url != NULL)
				strlcpy(e[i]->url, (const char *)url, sizeof(e[i]->url));
			i++;
		} else if (ret == SQLITE_DONE) {
			break;
		} else {
			sqlite3_finalize(stmt);
			RETURN_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		}
	}

DONE:
	sqlite3_finalize(stmt);
	return ret == SQLITE_DONE ? MPORT_OK : ret;
}

MPORT_PUBLIC_API int
mport_index_select_fastest_mirror(/*@in@*/ /*@null@*/ mportInstance *mport)
{
	/*@only@*/ mportMirrorEntry **mirrors = NULL;
	char hostname[256];
	long fastest = 1000;
	/*@observer@*/ const char *country = "us";
	int ret;

	if ((ret = mport_index_mirror_list(mport, &mirrors)) != MPORT_OK) {
		mport_index_mirror_entry_free_vec(mirrors);
		return ret;
	}

	for (mportMirrorEntry **entry = mirrors; entry != NULL && *entry != NULL; entry++) {
		const char *host = strstr((*entry)->url, "://");
		host = host != NULL ? host + 3 : (*entry)->url;
		strlcpy(hostname, host, sizeof(hostname));
		char *path = strchr(hostname, '/');
		if (path != NULL)
			*path = '\0';
		if (hostname[0] == '\0')
			continue;
		mport_call_msg_cb(mport, "Trying mirror %s %s", (*entry)->country, hostname);
		long rtt = ping(hostname);
		if (rtt != -1 && rtt < fastest) {
			fastest = rtt;
			country = (*entry)->country;
		}
	}

	mport_call_msg_cb(mport, "Using mirror %s with rtt %ld ms\n", country, fastest);
	ret = mport_setting_set(mport, MPORT_SETTING_MIRROR_REGION, country);
	mport_index_mirror_entry_free_vec(mirrors);
	return ret;
}

/*
 * Looks up a pkgname from the index and fills a vector of index entries
 * with the result.
 *
 * Globbing is supported, and the alias list is consulted.  The calling code
 * is responsible for freeing the memory allocated.  See
 * mport_index_entry_free_vec()
 */
MPORT_PUBLIC_API int
mport_index_lookup_pkgname(mportInstance *mport, const char *pkgname, mportIndexEntry ***entry_vec)
{
	char *lookup = NULL;
	int count;
	int i = 0, step;
	sqlite3_stmt *stmt;
	int ret = MPORT_OK;
	mportIndexEntry **e = NULL;

	if (mport == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "mport not initialized");
	}

	MPORT_CHECK_FOR_INDEX(mport, "mport_index_lookup_pkgname()")

	if (lookup_alias(mport, pkgname, &lookup) != MPORT_OK) {
		RETURN_CURRENT_ERROR;
	}

	if (mport_db_count(mport->db, &count,
		"SELECT count(*) FROM idx.packages  WHERE pkg GLOB %Q", lookup) != MPORT_OK) {
		free(lookup);
		lookup = NULL;
		RETURN_CURRENT_ERROR;
	}

	e = (mportIndexEntry **)calloc((size_t)count + 1, sizeof(mportIndexEntry *));
	if (e == NULL) {
		free(lookup);
		lookup = NULL;
		RETURN_ERROR(MPORT_ERR_FATAL, "Could not allocate memory for index entries");
	}
	*entry_vec = e;

	if (count == 0) {
		free(lookup);
		lookup = NULL;
		return MPORT_OK;
	}

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT pkg, version, comment, bundlefile, license, hash FROM idx.packages WHERE pkg GLOB %Q",
		lookup) != MPORT_OK) {
		ret = mport_err_code();
		goto DONE;
	}

	while (1) {
		step = sqlite3_step(stmt);

		if (step == SQLITE_ROW) {
			if ((e[i] = (mportIndexEntry *)calloc(1, sizeof(mportIndexEntry))) ==
			    NULL) {
				ret = MPORT_ERR_FATAL;
				goto DONE;
			}

			populate_row(stmt, e[i]);

			if (e[i]->pkgname == NULL || e[i]->version == NULL ||
			    e[i]->comment == NULL || e[i]->license == NULL ||
			    e[i]->bundlefile == NULL) {
				ret = MPORT_ERR_FATAL;
				goto DONE;
			}

			i++;
		} else if (step == SQLITE_DONE) {
			e[i] = NULL;
			goto DONE;
		} else {
			ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			goto DONE;
		}
	}

DONE:
	free(lookup);
	lookup = NULL;
	sqlite3_finalize(stmt);

	return ret;
}

/*
 * Return an owned copy of a default version stored in the attached index.
 * Older indexes do not contain default_versions; treat that as an unavailable
 * optional feature rather than an index error.
 */
MPORT_PUBLIC_API int
mport_index_get_default_version(
    /*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *name,
    /*@out@*/ char **version)
{
	sqlite3_stmt *stmt = NULL;
	const unsigned char *value;
	int ret = MPORT_OK;

	if (mport == NULL || name == NULL || version == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid default version lookup arguments");

	*version = NULL;
	MPORT_CHECK_FOR_INDEX(mport, "mport_index_get_default_version()")

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT 1 FROM idx.sqlite_master "
		"WHERE type='table' AND name='default_versions'") != MPORT_OK)
		RETURN_CURRENT_ERROR;

	if (sqlite3_step(stmt) != SQLITE_ROW) {
		sqlite3_finalize(stmt);
		return MPORT_OK;
	}
	sqlite3_finalize(stmt);
	stmt = NULL;

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT version FROM idx.default_versions WHERE name=%Q", name) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	switch (sqlite3_step(stmt)) {
	case SQLITE_ROW:
		value = sqlite3_column_text(stmt, 0);
		if (value == NULL || (*version = strdup((const char *)value)) == NULL)
			ret = SET_ERROR(MPORT_ERR_FATAL, "Invalid default version in index");
		break;
	case SQLITE_DONE:
		break;
	default:
		ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		break;
	}

	sqlite3_finalize(stmt);
	return ret;
}

/*
 * Find the newest version the index offers for an installed package, by
 * package name and then by origin.  Both outputs remain NULL when the index
 * does not carry the package; otherwise *pkgname is the index entry's name,
 * which differs from pack->name when only the origin matched.
 */
MPORT_PUBLIC_API int
mport_index_version_get(/*@notnull@*/ mportInstance *mport,
    /*@notnull@*/ mportPackageMeta *pack, /*@out@*/ /*@null@*/ char **pkgname,
    /*@out@*/ /*@null@*/ char **version)
{
	mportIndexEntry **entries = NULL;
	mportIndexEntry **e;
	mportIndexEntry *best = NULL;

	if (mport == NULL || pack == NULL || pkgname == NULL || version == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid index version lookup arguments");

	*pkgname = NULL;
	*version = NULL;

	if (pack->name == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Package name not defined");

	if (mport_index_lookup_pkgname(mport, pack->name, &entries) != MPORT_OK) {
		mport_index_entry_free_vec(entries);
		RETURN_CURRENT_ERROR;
	}

	if ((entries == NULL || *entries == NULL) && pack->origin != NULL &&
	    pack->origin[0] != '\0') {
		mport_index_entry_free_vec(entries);
		entries = NULL;
		if (mport_index_lookup_pkgname(mport, pack->origin, &entries) != MPORT_OK) {
			mport_index_entry_free_vec(entries);
			RETURN_CURRENT_ERROR;
		}
	}

	for (e = entries; e != NULL && *e != NULL; e++) {
		if ((*e)->version == NULL)
			continue;
		if (best == NULL || mport_version_cmp(best->version, (*e)->version) < 0)
			best = *e;
	}

	if (best != NULL) {
		*pkgname = strdup(best->pkgname);
		*version = strdup(best->version);
		if (*pkgname == NULL || *version == NULL) {
			free(*pkgname);
			free(*version);
			*pkgname = NULL;
			*version = NULL;
			mport_index_entry_free_vec(entries);
			RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
		}
	}

	mport_index_entry_free_vec(entries);
	return MPORT_OK;
}

/*
 * Resolve a package whose name embeds an interpreter version to the package
 * using the current repository default.  The output remains NULL when the
 * package is not versioned, the index is old, or the derived package is not
 * present in the index.
 */
int
mport_index_resolve_default_pkgname(
    /*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *pkgname,
    /*@out@*/ char **resolved)
{
	mportIndexEntry **entries = NULL;
	char *candidate = NULL;
	char *version = NULL;
	const char *default_name;
	int ret;

	if (mport == NULL || pkgname == NULL || resolved == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid default package lookup arguments");

	*resolved = NULL;
	if ((strncmp(pkgname, "python", 6) == 0 && pkgname[6] >= '0' && pkgname[6] <= '9') ||
	    (strncmp(pkgname, "py", 2) == 0 && pkgname[2] >= '0' && pkgname[2] <= '9')) {
		default_name = "python";
	} else if (strncmp(pkgname, "php", 3) == 0 && pkgname[3] >= '0' && pkgname[3] <= '9') {
		default_name = "php";
	} else if (strncmp(pkgname, "ruby", 4) == 0 && pkgname[4] >= '0' && pkgname[4] <= '9') {
		default_name = "ruby";
	} else {
		return MPORT_OK;
	}

	ret = mport_index_get_default_version(mport, default_name, &version);
	if (ret != MPORT_OK)
		return ret;
	if (version == NULL)
		return MPORT_OK;

	ret = build_default_pkgname(pkgname, default_name, version, &candidate);
	free(version);
	if (ret != MPORT_OK)
		return ret;
	if (candidate == NULL)
		return MPORT_OK;
	if (strcmp(candidate, pkgname) == 0) {
		mport_index_entry_free_vec(entries);
		free(candidate);
		return MPORT_OK;
	}

	if (mport_index_lookup_pkgname(mport, candidate, &entries) != MPORT_OK) {
		free(candidate);
		return mport_err_code();
	}
	if (entries != NULL && entries[0] != NULL) {
		*resolved = candidate;
		mport_index_entry_free_vec(entries);
		return MPORT_OK;
	}
	mport_index_entry_free_vec(entries);
	free(candidate);
	return MPORT_OK;
}

static int
compact_default_version(const char *version, char *compact, size_t compact_size)
{
	size_t j = 0;

	if (version == NULL || compact == NULL || compact_size == 0)
		return MPORT_ERR_FATAL;

	for (size_t i = 0; version[i] != '\0'; i++) {
		if (version[i] == '.')
			continue;
		if (version[i] < '0' || version[i] > '9' || j + 1 >= compact_size)
			return MPORT_ERR_FATAL;
		compact[j++] = version[i];
	}
	if (j == 0)
		return MPORT_ERR_FATAL;
	compact[j] = '\0';
	return MPORT_OK;
}

static int
build_default_pkgname(
    const char *pkgname, const char *default_name, const char *version, char **candidate)
{
	char compact[32];
	const char *rest;
	const char *prefix;
	size_t digits;

	*candidate = NULL;
	if (compact_default_version(version, compact, sizeof(compact)) != MPORT_OK)
		return MPORT_OK;

	if (strcmp(default_name, "python") == 0 && strncmp(pkgname, "python", 6) == 0) {
		prefix = "python";
		rest = pkgname + 6;
	} else if (strcmp(default_name, "php") == 0 && strncmp(pkgname, "php", 3) == 0) {
		prefix = "php";
		rest = pkgname + 3;
	} else if (strcmp(default_name, "ruby") == 0 && strncmp(pkgname, "ruby", 4) == 0) {
		prefix = "ruby";
		rest = pkgname + 4;
	} else if (strcmp(default_name, "python") == 0 && strncmp(pkgname, "py", 2) == 0) {
		prefix = "py";
		rest = pkgname + 2;
	} else {
		return MPORT_OK;
	}

	for (digits = 0; rest[digits] >= '0' && rest[digits] <= '9'; digits++)
		;
	/* The encoded framework versions contain at least major and minor
	 * digits.  Names such as python3 are compatibility metapackages, not
	 * packages tied to an old default. */
	if (digits < 2)
		return MPORT_OK;

	/* Versioned Python, PHP, and Ruby modules use a '-' after the prefix.
	 * Interpreter packages use the versioned name with no suffix. */
	if (rest[digits] != '\0' && rest[digits] != '-')
		return MPORT_OK;

	if (strcmp(prefix, "ruby") == 0 && rest[digits] == '\0') {
		*candidate = strdup("ruby");
	} else if (asprintf(candidate, "%s%s%s", prefix, compact, rest + digits) == -1) {
		*candidate = NULL;
		return MPORT_ERR_FATAL;
	}

	return *candidate == NULL ? MPORT_ERR_FATAL : MPORT_OK;
}

int
mport_index_select_pkgname(mportInstance *mport, const char *pkgname, const char *msg,
    mportIndexEntry ***entry_vec, mportIndexEntry **selected)
{
	mportIndexEntry **entries = NULL;
	int choice = 0;
	int count = 0;

	if (entry_vec == NULL || selected == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Package selection arguments are invalid");

	*entry_vec = NULL;
	*selected = NULL;

	if (mport_index_lookup_pkgname(mport, pkgname, &entries) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	*entry_vec = entries;

	if (entries == NULL || entries[0] == NULL)
		return MPORT_OK;

	while (entries[count] != NULL)
		count++;

	if (count > 1) {
		choice = mport_call_select_cb(
		    mport, msg == NULL ? "Multiple packages match your query." : msg, entries, 0);
		if (choice < 0) {
			mport_index_entry_free_vec(entries);
			*entry_vec = NULL;
			SET_ERROR(MPORT_ERR_FATAL, "Package selection cancelled");
			RETURN_CURRENT_ERROR;
		}
		if (choice >= count) {
			mport_index_entry_free_vec(entries);
			*entry_vec = NULL;
			SET_ERROR(MPORT_ERR_FATAL,
			    "Package selection callback returned an invalid choice");
			RETURN_CURRENT_ERROR;
		}
	}

	*selected = entries[choice];

	return MPORT_OK;
}

/*
 * Look up index entries containing the term. Supports unix style globs.
 * e.g. mport_index_search_term(mport, &indexEntry, 'gmake');
 *
 * Simplified version of mport_index_search();
 */
MPORT_PUBLIC_API int
mport_index_search_term(mportInstance *mport, mportIndexEntry ***entry_vec, char *search_term)
{

	sqlite3_stmt *stmt = NULL;
	int ret = MPORT_OK;
	int len;
	int i = 0, step;
	mportIndexEntry **e = NULL;
	char *term = NULL;

	if (mport == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "mport not initialized");
	}

	if (search_term == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "search term is undefined");

	if (strstr(search_term, "*") != NULL)
		term = strdup(search_term);
	else if (asprintf(&term, "*%s*", search_term) == -1)
		RETURN_ERROR(MPORT_ERR_FATAL, "Could not allocate memory");

	if (mport_db_count(mport->db, &len,
		"SELECT count(*) FROM idx.packages WHERE pkg glob %Q or comment glob %Q", term,
		term) != MPORT_OK) {
		free(term);
		RETURN_CURRENT_ERROR;
	}

	e = (mportIndexEntry **)calloc((size_t)len + 1, sizeof(mportIndexEntry *));
	if (e == NULL) {
		free(term);
		RETURN_ERROR(MPORT_ERR_FATAL, "Could not allocate memory");
	}
	*entry_vec = e;

	if (len == 0) {
		free(term);
		term = NULL;
		return MPORT_OK;
	}

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT pkg, version, comment, bundlefile, license, hash, type FROM idx.packages WHERE pkg glob %Q or comment glob %Q",
		term, term) != MPORT_OK) {
		sqlite3_finalize(stmt);
		free(term);
		term = NULL;
		RETURN_CURRENT_ERROR;
	}

	while (1) {
		step = sqlite3_step(stmt);

		if (step == SQLITE_ROW) {
			if ((e[i] = (mportIndexEntry *)calloc(1, sizeof(mportIndexEntry))) ==
			    NULL) {
				ret = MPORT_ERR_FATAL;
				break;
			}

			populate_row(stmt, e[i]);

			if (e[i]->pkgname == NULL || e[i]->version == NULL ||
			    e[i]->comment == NULL || e[i]->license == NULL ||
			    e[i]->bundlefile == NULL) {
				ret = MPORT_ERR_FATAL;
				break;
			}

			i++;
		} else if (step == SQLITE_DONE) {
			e[i] = NULL;
			break;
		} else {
			ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			break;
		}
	}

	sqlite3_finalize(stmt);
	free(term);
	term = NULL;

	return ret;
}

/* mport_index_search(mportInstance *mport, mportIndexEntry ***entry_vec, const char *where, ...)
 *
 * Allocate and populate the index meta for the given package in the index.
 *
 * 'where' and the vargs are used to be build a where clause.  For example to search by
 * name:
 *
 * mport_index_search(mport, &indexEntries, "pkg=%Q", name);
 *
 * indexEntries is set to an empty allocated list and MPORT_OK is returned if no packages where
 * found.
 */
MPORT_PUBLIC_API int
mport_index_search(mportInstance *mport, mportIndexEntry ***entry_vec, const char *fmt, ...)
{
	va_list args;
	sqlite3_stmt *stmt;
	int ret = MPORT_OK;
	int len;
	int i = 0, step;
	char *where;
	mportIndexEntry **e;

	va_start(args, fmt);
	where = sqlite3_vmprintf(fmt, args);
	va_end(args);

	if (mport == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "mport not initialized");
	}

	sqlite3 *db = mport->db;

	if (where == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "Could not build where clause");
	}

	if (mport_db_count(mport->db, &len, "SELECT count(*) FROM idx.packages  WHERE %s", where) !=
	    MPORT_OK) {
		RETURN_CURRENT_ERROR;
	}

	e = (mportIndexEntry **)calloc((size_t)len + 1, sizeof(mportIndexEntry *));
	if (e == NULL) {
		sqlite3_free(where);
		RETURN_ERROR(MPORT_ERR_FATAL, "Could not allocate memory");
	}
	*entry_vec = e;

	if (len == 0) {
		sqlite3_free(where);
		return MPORT_OK;
	}

	if (mport_db_prepare(db, &stmt,
		"SELECT pkg, version, comment, bundlefile, license, hash, type FROM idx.packages WHERE %s",
		where) != MPORT_OK) {
		sqlite3_free(where);
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	while (1) {
		step = sqlite3_step(stmt);

		if (step == SQLITE_ROW) {
			if ((e[i] = (mportIndexEntry *)calloc(1, sizeof(mportIndexEntry))) ==
			    NULL) {
				ret = MPORT_ERR_FATAL;
				break;
			}

			populate_row(stmt, e[i]);

			if (e[i]->pkgname == NULL || e[i]->version == NULL ||
			    e[i]->comment == NULL || e[i]->license == NULL ||
			    e[i]->bundlefile == NULL) {
				ret = MPORT_ERR_FATAL;
				break;
			}

			i++;
		} else if (step == SQLITE_DONE) {
			e[i] = NULL;
			break;
		} else {
			ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			break;
		}
	}

	sqlite3_free(where);
	sqlite3_finalize(stmt);

	return ret;
}

MPORT_PUBLIC_API int
mport_index_list(mportInstance *mport, mportIndexEntry ***entry_vec)
{
	sqlite3_stmt *stmt;
	int ret = MPORT_OK;
	int len;
	int i = 0, step;
	sqlite3 *db = mport->db;
	mportIndexEntry **e;

	if (mport_db_count(mport->db, &len, "SELECT count(*) FROM idx.packages") != MPORT_OK)
		RETURN_CURRENT_ERROR;

	e = (mportIndexEntry **)calloc((size_t)len + 1, sizeof(mportIndexEntry *));
	*entry_vec = e;

	if (len == 0) {
		return MPORT_OK;
	}

	if (mport_db_prepare(db, &stmt,
		"SELECT pkg, version, comment, bundlefile, license, hash FROM idx.packages") !=
	    MPORT_OK) {
		sqlite3_finalize(stmt);
		RETURN_CURRENT_ERROR;
	}

	while (1) {
		step = sqlite3_step(stmt);

		if (step == SQLITE_ROW) {
			if ((e[i] = (mportIndexEntry *)calloc(1, sizeof(mportIndexEntry))) ==
			    NULL) {
				ret = MPORT_ERR_FATAL;
				break;
			}

			populate_row(stmt, e[i]);

			if (e[i]->pkgname == NULL || e[i]->version == NULL ||
			    e[i]->comment == NULL || e[i]->license == NULL ||
			    e[i]->bundlefile == NULL) {
				ret = MPORT_ERR_FATAL;
				break;
			}

			i++;
		} else if (step == SQLITE_DONE) {
			e[i] = NULL;
			break;
		} else {
			ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			break;
		}
	}

	sqlite3_finalize(stmt);

	return ret;
}

MPORT_PUBLIC_API int
mport_moved_lookup(mportInstance *mport, const char *origin, mportIndexMovedEntry ***entry_vec)
{
	int count;
	int i = 0, step;
	sqlite3_stmt *stmt = NULL;
	int ret = MPORT_OK;
	mportIndexMovedEntry **e = NULL;

	if (mport == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "mport not initialized");
	}

	MPORT_CHECK_FOR_INDEX(mport, "mport_moved_lookup()")

	if (mport_db_count(mport->db, &count, "SELECT count(*) FROM idx.moved  WHERE port = %Q",
		origin) != MPORT_OK) {
		RETURN_CURRENT_ERROR;
	}

	e = (mportIndexMovedEntry **)calloc((size_t)count + 1, sizeof(mportIndexMovedEntry *));
	if (e == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "Could not allocate memory for moved entries");
	}
	*entry_vec = e;

	if (count == 0) {
		return MPORT_OK;
	}

	if (mport_db_prepare(mport->db, &stmt,
		"SELECT port, moved_to, why, date FROM idx.moved WHERE port = %Q",
		origin) != MPORT_OK) {
		ret = mport_err_code();
		goto MOVED_DONE;
	}

	while (1) {
		step = sqlite3_step(stmt);

		if (step == SQLITE_ROW) {
			if ((e[i] = (mportIndexMovedEntry *)calloc(
				 1, sizeof(mportIndexMovedEntry))) == NULL) {
				ret = MPORT_ERR_FATAL;
				goto MOVED_DONE;
			}

			const unsigned char *port = sqlite3_column_text(stmt, 0);
			const unsigned char *moved_to = sqlite3_column_text(stmt, 1);
			const unsigned char *why = sqlite3_column_text(stmt, 2);
			const unsigned char *date = sqlite3_column_text(stmt, 3);
			/* Downloaded MOVED columns are nullable; calloc left the
			   fields as empty strings, so only copy non-NULL values. */
			if (port != NULL)
				strlcpy(e[i]->port, (const char *)port, sizeof(e[i]->port));
			if (moved_to != NULL)
				strlcpy(
				    e[i]->moved_to, (const char *)moved_to, sizeof(e[i]->moved_to));
			if (why != NULL)
				strlcpy(e[i]->why, (const char *)why, sizeof(e[i]->why));
			if (date != NULL)
				strlcpy(e[i]->date, (const char *)date, sizeof(e[i]->date));

			// TODO: fix
			char *orig_pkg = NULL;
			if (lookup_alias_inverse(mport, origin, &orig_pkg) == MPORT_OK &&
			    orig_pkg != NULL) {
				strlcpy(e[i]->pkgname, orig_pkg, 128); // original package name
				free(orig_pkg);
			}

			char *moved_pkg = NULL;
			if (e[i]->moved_to[0] != '\0' &&
			    lookup_alias_inverse(mport, e[i]->moved_to, &moved_pkg) != MPORT_OK) {
				ret = mport_err_code();
				goto MOVED_DONE;
			} else if (moved_pkg != NULL) {
				strlcpy(e[i]->moved_to_pkgname, moved_pkg, 128);
				free(moved_pkg);
			}

			i++;
		} else if (step == SQLITE_DONE) {
			e[i] = NULL;
			goto MOVED_DONE;
		} else {
			ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
			goto MOVED_DONE;
		}
	}

MOVED_DONE:
	sqlite3_finalize(stmt);
	return ret;
}

static void
populate_row(sqlite3_stmt *stmt, mportIndexEntry *e)
{
	const unsigned char *pkgname;
	const unsigned char *version;
	const unsigned char *comment;
	const unsigned char *bundlefile;
	const unsigned char *license;
	const unsigned char *hash;

	pkgname = sqlite3_column_text(stmt, 0);
	version = sqlite3_column_text(stmt, 1);
	comment = sqlite3_column_text(stmt, 2);
	bundlefile = sqlite3_column_text(stmt, 3);
	license = sqlite3_column_text(stmt, 4);
	hash = sqlite3_column_text(stmt, 5);

	e->pkgname = (pkgname == NULL) ? NULL : strdup((const char *)pkgname);
	e->version = (version == NULL) ? NULL : strdup((const char *)version);
	e->comment = (comment == NULL) ? NULL : strdup((const char *)comment);
	e->bundlefile = (bundlefile == NULL) ? NULL : strdup((const char *)bundlefile);
	e->license = (license == NULL) ? NULL : strdup((const char *)license);
	e->hash = (hash == NULL) ? NULL : strdup((const char *)hash);

	if (sqlite3_column_type(stmt, 6) == SQLITE_INTEGER) {
		e->type = sqlite3_column_int(stmt, 6);
	}
}

static int
lookup_alias_inverse(mportInstance *mport, const char *query, char **result)
{
	sqlite3_stmt *stmt = NULL;
	int ret = MPORT_OK;
	const char *str;

	if (mport == NULL || query == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid parameters to lookup_alias_inverse");
	}

	if (mport_db_prepare(mport->db, &stmt, "SELECT pkg FROM idx.aliases WHERE pkg=%Q", query) !=
	    MPORT_OK)
		RETURN_CURRENT_ERROR;

	switch (sqlite3_step(stmt)) {
	case SQLITE_ROW:
		str = (const char *)sqlite3_column_text(stmt, 0);
		if (str != NULL)
			*result = strdup(str);
		else
			*result = NULL;
		break;
	case SQLITE_DONE:
		*result = strdup(query);
		break;
	default:
		ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		break;
	}

	sqlite3_finalize(stmt);

	if (ret == MPORT_OK && *result == NULL)
		ret = SET_ERROR(MPORT_ERR_FATAL, "Out of memory");

	return ret;
}

static int
lookup_alias(mportInstance *mport, const char *query, char **result)
{
	sqlite3_stmt *stmt = NULL;
	int ret = MPORT_OK;
	const char *str;

	if (mport == NULL || query == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid parameters to lookup_alias");
	}

	// assumes that query is an alias|pkg maps to origin|pkgname e.g.
	// www/py-qt5-webkit|py27-qt5-webkit
	if (mport_db_prepare(mport->db, &stmt,
		"SELECT pkg FROM idx.aliases WHERE alias=%Q ORDER BY pkg desc", query) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	switch (sqlite3_step(stmt)) {
	case SQLITE_ROW:
		str = (const char *)sqlite3_column_text(stmt, 0);
		if (str != NULL)
			*result = strdup(str);
		else
			*result = NULL;
		break;
	case SQLITE_DONE:
		*result = strdup(query);
		break;
	default:
		ret = SET_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(mport->db));
		break;
	}

	sqlite3_finalize(stmt);

	if (ret == MPORT_OK && *result == NULL)
		ret = SET_ERROR(MPORT_ERR_FATAL, "Out of memory");

	return ret;
}

/* free a vector of mportIndexEntry structs */
MPORT_PUBLIC_API void
mport_index_entry_free_vec(mportIndexEntry **e)
{
	mportIndexEntry **e_orig = e;

	if (e == NULL) {
		return;
	}

	while (*e != NULL) {
		mport_index_entry_free(*e);
		e++;
	}

	free(e_orig);
	e_orig = NULL;
}

/* free a mportIndexEntry struct */
MPORT_PUBLIC_API void
mport_index_entry_free(mportIndexEntry *e)
{

	if (e == NULL) {
		return;
	}

	free(e->pkgname);
	free(e->comment);
	free(e->version);
	free(e->bundlefile);
	free(e->license);
	free(e->hash);
	free(e);
}

void
mport_index_moved_entry_free_vec(mportIndexMovedEntry **e)
{
	mportIndexMovedEntry **e_orig = e;

	if (e == NULL) {
		return;
	}

	while (*e != NULL) {
		free(*e);
		e++;
	}

	free(e_orig);
	e_orig = NULL;
}

MPORT_PUBLIC_API void
mport_index_mirror_entry_free_vec(mportMirrorEntry **e)
{
	mportMirrorEntry **e_orig = e;

	if (e == NULL) {
		return;
	}

	while (*e != NULL) {
		mport_index_mirror_entry_free(*e);
		e++;
	}

	free(e_orig);
	e_orig = NULL;
}

MPORT_PUBLIC_API void
mport_index_mirror_entry_free(mportMirrorEntry *e)
{

	if (e == NULL) {
		return;
	}

	free(e);
}
