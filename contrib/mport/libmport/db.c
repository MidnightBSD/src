/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2013-2026 Lucas Holt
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

#include <sqlite3.h>
#include <stdlib.h>
#include <unistd.h>
#include "mport.h"
#include "mport_private.h"

static int mport_upgrade_master_schema_0to2(sqlite3 *);
static int mport_upgrade_master_schema_2to3(sqlite3 *);
static int mport_upgrade_master_schema_3to4(sqlite3 *);
static int mport_upgrade_master_schema_4to6(sqlite3 *);
static int mport_upgrade_master_schema_6to7(sqlite3 *);
static int mport_upgrade_master_schema_7to8(sqlite3 *);
static int mport_upgrade_master_schema_8to9(sqlite3 *);
static int mport_upgrade_master_schema_9to10(sqlite3 *);
static int mport_upgrade_master_schema_10to11(sqlite3 *);
static int mport_upgrade_master_schema_11to12(sqlite3 *);
static int mport_upgrade_master_schema_12to13(sqlite3 *);
static int mport_upgrade_master_schema_13to14(sqlite3 *);
static int mport_upgrade_master_schema_15to16(sqlite3 *);
static int create_config_schema(sqlite3 *);

static int insert_meta_values(sqlite3 *db, char *key, char *value);

/* mport_db_harden(sqlite3 *db)
 *
 * Registry, index and bundle databases are not trusted: refuse to run
 * functions from SQL stored in their schemas (triggers, views) and block
 * SQL that can corrupt the database file.  Call right after opening a
 * connection; databases ATTACHed to it later are covered too.
 */
int
mport_db_harden(sqlite3 *db)
{
	if (sqlite3_db_config(db, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, (int *)NULL) != SQLITE_OK ||
	    sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 1, (int *)NULL) != SQLITE_OK)
		RETURN_ERROR(MPORT_ERR_FATAL, sqlite3_errmsg(db));

	return MPORT_OK;
}

/* mport_db_do(sqlite3 *db, const char *sql, ...)
 *
 * A wrapper for executing a single sql query.  Takes a sqlite3 struct
 * pointer, a format string and a list of args.  See the documentation for
 * sqlite3_vmprintf() for format information.
 */
int
mport_db_do(sqlite3 *db, const char *fmt, ...)
{
	va_list args;
	char *sql = NULL;
	int result = MPORT_OK;
	char *err = NULL;

	va_start(args, fmt);

	sql = sqlite3_vmprintf(fmt, args);

	va_end(args);

	if (sql == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Couldn't allocate memory for sql statement");

	int sqlcode = sqlite3_exec(db, sql, 0, 0, 0);
	/* if we get an error code, we want to run it again in some cases */
	if (sqlcode == SQLITE_BUSY || sqlcode == SQLITE_LOCKED) {
		sleep(1);
		if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) {
			err = (char *)sqlite3_errmsg(db);
			result = MPORT_ERR_FATAL;
		}
	} else if (sqlcode != SQLITE_OK) {
		err = (char *)sqlite3_errmsg(db);
		result = MPORT_ERR_FATAL;
	}

	if (result == MPORT_ERR_FATAL)
		SET_ERRORX(result, "sql error preparing '%s' : %s", sql, err);

	sqlite3_free(sql);
	sql = NULL;

	return result;
}

/* mport_db_prepare(sqlite3 *, sqlite3_stmt **, const char *, ...)
 *
 * A wrapper for preparing sqlite statements into statement structs.
 * This function returns MPORT_OK on success.  The sqlite3_stmt pointer
 * is set to NULL on every path where this function does not return
 * MPORT_OK, so callers may safely sqlite3_finalize() it in error handlers.
 */
int
mport_db_prepare(sqlite3 *db, sqlite3_stmt **stmt, const char *fmt, ...)
{
	va_list args;
	char *sql = NULL;
	int result = MPORT_OK;
	char *err = NULL;

	*stmt = NULL;

	va_start(args, fmt);
	sql = sqlite3_vmprintf(fmt, args);
	va_end(args);

	if (sql == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Couldn't allocate memory for sql statement");

	int sqlcode = sqlite3_prepare_v2(db, sql, -1, stmt, NULL);
	if (sqlcode == SQLITE_BUSY || sqlcode == SQLITE_LOCKED) {
		sleep(1);
		if (sqlite3_prepare_v2(db, sql, -1, stmt, NULL) != SQLITE_OK) {
			err = (char *)sqlite3_errmsg(db);
			result = MPORT_ERR_FATAL;
		}
	} else if (sqlcode != SQLITE_OK) {
		err = (char *)sqlite3_errmsg(db);
		result = MPORT_ERR_FATAL;
	}

	if (result == MPORT_ERR_FATAL) {
		if (err != NULL) {
			SET_ERRORX(result, "sql error preparing '%s' : %s", sql, err);
		} else {
			SET_ERRORX(result, "sql error preparing '%s'", sql);
		}
	}

	sqlite3_free(sql);
	sql = NULL;

	return result;
}

int
mport_db_count(sqlite3 *db, int *count, const char *fmt, ...)
{
	va_list args;
	char *sql = NULL;
	int result = MPORT_OK;
	char *err = NULL;
	int realCount = 0;

	*count = 0;

	va_start(args, fmt);
	sql = sqlite3_vmprintf(fmt, args);
	va_end(args);

	if (sql == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Couldn't allocate memory for sql statement");

	sqlite3_stmt *stmt = NULL;
	int sqlcode = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
	if (sqlcode == SQLITE_BUSY || sqlcode == SQLITE_LOCKED) {
		sleep(2);
		if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
			err = (char *)sqlite3_errmsg(db);
			result = MPORT_ERR_FATAL;
		}
	} else if (sqlcode != SQLITE_OK) {
		err = (char *)sqlite3_errmsg(db);
		result = MPORT_ERR_FATAL;
	}

	if (result == MPORT_ERR_FATAL)
		SET_ERRORX(result, "sql error preparing '%s' : %s", sql, err);

	sqlite3_free(sql);
	sql = NULL;

	if (result != MPORT_OK)
		return result;

	/* A COUNT(*) query always yields exactly one row; a non-row step
	   (e.g. SQLITE_BUSY) is an error. Report it rather than returning
	   MPORT_OK with *count unset, which callers use as an allocation size. */
	if (sqlite3_step(stmt) != SQLITE_ROW) {
		SET_ERRORX(MPORT_ERR_FATAL, "sql error counting: %s", sqlite3_errmsg(db));
		sqlite3_finalize(stmt);
		return MPORT_ERR_FATAL;
	}

	realCount = sqlite3_column_int(stmt, 0);
	sqlite3_finalize(stmt);
	*count = realCount;

	return result;
}

/* mport_attach_stub_db(sqlite *db, const char *tmpdir)
 *
 * Attaches tmpdir/MPORT_STUB_DB_FILE to the given database handle as
 * 'stub'.  (stub.table to access a table in the stub db)
 *
 * Returns MPORT_OK on success.
 */
int
mport_attach_stub_db(sqlite3 *db, const char *dir)
{
	char *file = NULL;

	if (asprintf(&file, "%s/%s", dir, MPORT_STUB_DB_FILE) == -1)
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory");

	if (mport_db_do(db, "ATTACH %Q AS stub", file) != MPORT_OK) {
		/* it might be attached already on error */
		if (mport_detach_stub_db(db) == MPORT_OK) {
			if (mport_db_do(db, "ATTACH %Q AS stub", file) != MPORT_OK) {
				free(file);
				file = NULL;
				RETURN_CURRENT_ERROR;
			}
		} else {
			free(file);
			file = NULL;
			RETURN_CURRENT_ERROR;
		}
	}

	free(file);
	file = NULL;

	return (MPORT_OK);
}

/* mport_detach_stub_db(sqlite *db)
 *
 * The inverse of mport_attach_stub_db().
 *
 * Returns MPORT_OK on success.
 */
int
mport_detach_stub_db(sqlite3 *db)
{

	if (db == NULL) {
		RETURN_ERROR(MPORT_ERR_WARN, "Null sqlite3 database handle for stub database");
	}

	if (mport_db_do(db, "DETACH stub") != MPORT_OK)
		RETURN_CURRENT_ERROR;

	return (MPORT_OK);
}

#define RUN_SQL(db, sql)                      \
	if (mport_db_do(db, sql) != MPORT_OK) \
	RETURN_CURRENT_ERROR

static int
insert_meta_values(sqlite3 *db, char *key, char *value)
{
	return mport_db_do(db, "INSERT INTO meta VALUES (%Q, %Q)", key, value);
}

int
mport_generate_stub_schema(mportInstance *mport, sqlite3 *db)
{
	char *ptr = NULL;

	/* create metadata for package, useful for annotations in master db */
	RUN_SQL(db, "CREATE TABLE meta (field text NOT NULL, value text NOT NULL)");
	insert_meta_values(db, "bundle_format_version", MPORT_BUNDLE_VERSION_STR);
	RUN_SQL(db, "INSERT INTO meta VALUES (\"build_timestamp\", datetime('now'))");

	/* keep a reason such as an unreadable ABI_FILE rather than replace it */
	(void)mport_set_err(MPORT_OK, NULL);
	ptr = mport_get_osrelease(mport);
	if (ptr == NULL) {
		if (mport_err_code() != MPORT_OK)
			RETURN_CURRENT_ERROR;
		RETURN_ERROR(MPORT_ERR_FATAL, "OS Release could not be determined");
	}
	insert_meta_values(db, "os_release", ptr);
	free(ptr);

	ptr = mport_get_osreleasedate();
	if (ptr == NULL) {
		if (mport_err_code() != MPORT_OK)
			RETURN_CURRENT_ERROR;
		RETURN_ERROR(MPORT_ERR_FATAL, "OS Release Date could not be determined");
	}
	insert_meta_values(db, "MidnightBSD_version", ptr);
	free(ptr);
	ptr = NULL;

	RUN_SQL(db,
	    "CREATE TABLE assets (pkg text not NULL, type int NOT NULL, data text, checksum text, owner text, grp text, mode text)");
	RUN_SQL(db,
	    "CREATE TABLE packages (pkg text NOT NULL, version text NOT NULL, origin text NOT NULL, lang text, options text, prefix text NOT NULL, comment text, os_release text NOT NULL, cpe text NOT NULL, deprecated text, expiration_date int64, no_provide_shlib int NOT NULL, flavor text, type int NOT NULL, flatsize int64 NOT NULL)");
	RUN_SQL(db,
	    "CREATE TABLE conflicts (pkg text NOT NULL, conflict_pkg text NOT NULL, conflict_version text NOT NULL)");
	RUN_SQL(db,
	    "CREATE TABLE depends (pkg text NOT NULL, depend_pkgname text NOT NULL, depend_pkgversion text, depend_port text NOT NULL)");
	RUN_SQL(db, "CREATE TABLE categories (pkg text NOT NULL, category text NOT NULL)");
	RUN_SQL(db, "CREATE TABLE shlibs_provided (pkg text NOT NULL, name text NOT NULL)");
	RUN_SQL(db, "CREATE TABLE shlibs_required (pkg text NOT NULL, name text NOT NULL)");

	return (MPORT_OK);
}

int
mport_bundle_set_format(/*@notnull@*/ sqlite3 *db)
{

	return mport_db_do(db,
	    "UPDATE meta SET value=%d WHERE field='bundle_format_version' "
	    "AND EXISTS (SELECT 1 FROM assets WHERE type=%d)",
	    MPORT_BUNDLE_CONFIG_VERSION, ASSET_CONFIG);
}

/* Run one upgrade step; the caller owns the surrounding transaction. */
#define UPGRADE_STEP(fn)                      \
	do {                                  \
		if (fn(db) != MPORT_OK)       \
			RETURN_CURRENT_ERROR; \
	} while (0)

static int
run_master_schema_upgrades(sqlite3 *db, int databaseVersion)
{
	switch (databaseVersion) {
	case 0:
	case 1:
		UPGRADE_STEP(mport_upgrade_master_schema_0to2);
		UPGRADE_STEP(mport_upgrade_master_schema_2to3);
		UPGRADE_STEP(mport_upgrade_master_schema_4to6);
		UPGRADE_STEP(mport_upgrade_master_schema_6to7);
		UPGRADE_STEP(mport_upgrade_master_schema_7to8);
		UPGRADE_STEP(mport_upgrade_master_schema_8to9);
		UPGRADE_STEP(mport_upgrade_master_schema_9to10);
		UPGRADE_STEP(mport_upgrade_master_schema_10to11);
		UPGRADE_STEP(mport_upgrade_master_schema_11to12);
		UPGRADE_STEP(mport_upgrade_master_schema_12to13);
		UPGRADE_STEP(mport_upgrade_master_schema_13to14);
		UPGRADE_STEP(mport_upgrade_master_schema_14to15);
		UPGRADE_STEP(mport_upgrade_master_schema_15to16);
		UPGRADE_STEP(create_config_schema);
		break;
	case 2:
		UPGRADE_STEP(mport_upgrade_master_schema_2to3);
		/* falls through */
	case 3:
		UPGRADE_STEP(mport_upgrade_master_schema_3to4);
		/* falls through */
	case 4:
		/* falls through */
	case 5:
		UPGRADE_STEP(mport_upgrade_master_schema_4to6);
		/* falls through */
	case 6:
		UPGRADE_STEP(mport_upgrade_master_schema_6to7);
		/* falls through */
	case 7:
		UPGRADE_STEP(mport_upgrade_master_schema_7to8);
		/* falls through */
	case 8:
		UPGRADE_STEP(mport_upgrade_master_schema_8to9);
		/* falls through */
	case 9:
		UPGRADE_STEP(mport_upgrade_master_schema_9to10);
		/* falls through */
	case 10:
		UPGRADE_STEP(mport_upgrade_master_schema_10to11);
		/* falls through */
	case 11:
		UPGRADE_STEP(mport_upgrade_master_schema_11to12);
		/* falls through */
	case 12:
		UPGRADE_STEP(mport_upgrade_master_schema_12to13);
		/* falls through */
	case 13:
		UPGRADE_STEP(mport_upgrade_master_schema_13to14);
		/* falls through */
	case 14:
		UPGRADE_STEP(mport_upgrade_master_schema_14to15);
		/* falls through */
	case 15:
		UPGRADE_STEP(mport_upgrade_master_schema_15to16);
		/* falls through */
	case 16:
		UPGRADE_STEP(create_config_schema);
		break;
	default:
		RETURN_ERROR(MPORT_ERR_FATAL, "Invalid master database version");
	}

	return (MPORT_OK);
}

/*
 * Bring the master database up to MPORT_MASTER_VERSION.
 *
 * Every step and the version bump run in one transaction. SQLite DDL is
 * transactional, so a failure part way (a locked registry, a step that no
 * longer applies) leaves the schema and user_version exactly as they were
 * instead of a half-upgraded database that the old version number makes
 * mport try, and fail, to upgrade again on every start.
 */
int
mport_upgrade_master_schema(sqlite3 *db, int databaseVersion)
{
	if (databaseVersion == MPORT_MASTER_VERSION)
		return MPORT_OK;

	if (mport_db_do(db, "BEGIN IMMEDIATE TRANSACTION") != MPORT_OK)
		RETURN_CURRENT_ERROR;

	if (run_master_schema_upgrades(db, databaseVersion) != MPORT_OK ||
	    mport_set_database_version(db) != MPORT_OK ||
	    mport_db_do(db, "COMMIT TRANSACTION") != MPORT_OK) {
		/* sqlite3_exec directly so the rollback cannot clobber the error */
		(void)sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
		RETURN_CURRENT_ERROR;
	}

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_0to2(sqlite3 *db)
{

	RUN_SQL(db, "ALTER TABLE packages ADD COLUMN os_release text;");
	RUN_SQL(db, "update packages set os_release='0.4';");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_2to3(sqlite3 *db)
{

	RUN_SQL(db, "ALTER TABLE packages ADD COLUMN cpe text;");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_3to4(sqlite3 *db)
{
	RUN_SQL(db, "ALTER TABLE Packages ADD COLUMN locked int;");
	RUN_SQL(db, "update packages set locked=0;");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_4to6(sqlite3 *db)
{
	RUN_SQL(db, "ALTER TABLE assets ADD COLUMN owner text;");
	RUN_SQL(db, "ALTER TABLE assets ADD COLUMN grp text;");
	RUN_SQL(db, "ALTER TABLE assets ADD COLUMN mode text;");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_6to7(sqlite3 *db)
{
	RUN_SQL(db, "ALTER TABLE packages ADD COLUMN deprecated text");
	RUN_SQL(db, "ALTER TABLE packages ADD COLUMN expiration_date int64");
	RUN_SQL(db, "ALTER TABLE packages ADD COLUMN no_provide_shlib int");
	RUN_SQL(db, "ALTER TABLE packages ADD COLUMN flavor text");

	RUN_SQL(db, "update packages set no_provide_shlib = 0");
	RUN_SQL(db, "update packages set expiration_date = 0");
	RUN_SQL(db, "update packages set deprecated = ''");
	RUN_SQL(db, "update packages set flavor = ''");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_7to8(sqlite3 *db)
{
	RUN_SQL(db, "ALTER TABLE packages ADD COLUMN automatic int");

	RUN_SQL(db, "update packages set automatic = 0");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_8to9(sqlite3 *db)
{
	RUN_SQL(db, "ALTER TABLE packages ADD COLUMN install_date int64 NOT NULL default '0'");

	RUN_SQL(db, "update packages set install_date = 0");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_9to10(sqlite3 *db)
{
	RUN_SQL(db, "ALTER TABLE packages ADD COLUMN type int NOT NULL default '0'");

	RUN_SQL(db, "update packages set type = 0");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_10to11(sqlite3 *db)
{
	RUN_SQL(db, "ALTER TABLE packages ADD COLUMN flatsize int64 NOT NULL default '0'");

	RUN_SQL(db, "update packages set flatsize = 0");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_11to12(sqlite3 *db)
{
	RUN_SQL(db,
	    "INSERT OR IGNORE INTO settings VALUES (\"" MPORT_SETTING_HANDLE_RC_SCRIPTS
	    "\", \"yes\")");
	RUN_SQL(db,
	    "INSERT OR IGNORE INTO settings VALUES (\"" MPORT_SETTING_REPO_AUTOUPDATE
	    "\", \"yes\")");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_12to13(sqlite3 *db)
{
	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS conflicts (pkg text NOT NULL, conflict_pkg text NOT NULL, conflict_version text NOT NULL)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS conflicts_pkg ON conflicts (pkg, conflict_pkg)");
	RUN_SQL(db, "DROP INDEX IF EXISTS settings_name");
	/* mport_upgrade_master_schema() runs the whole upgrade in one transaction */
	RUN_SQL(db,
	    "CREATE TABLE temp_settings AS SELECT MIN(rowid) as rowid, name, val FROM settings GROUP BY name;");
	RUN_SQL(db, "DELETE FROM settings WHERE rowid NOT IN (SELECT rowid FROM temp_settings);");
	RUN_SQL(db, "DROP TABLE temp_settings;");
	RUN_SQL(db, "CREATE UNIQUE INDEX IF NOT EXISTS settings_name_unique ON settings (name)");

	return (MPORT_OK);
}

static int
mport_upgrade_master_schema_13to14(sqlite3 *db)
{
	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS annotation (pkg text NOT NULL, tag TEXT NOT NULL, val TEXT NOT NULL, PRIMARY KEY (pkg, tag))");

	return (MPORT_OK);
}

/* shared libraries each package provides and requires (see shlib.c) */
int
mport_upgrade_master_schema_14to15(sqlite3 *db)
{
	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS shlibs_provided (pkg text NOT NULL, name text NOT NULL)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS shlibs_provided_pkg ON shlibs_provided (pkg)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS shlibs_provided_name ON shlibs_provided (name)");
	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS shlibs_required (pkg text NOT NULL, name text NOT NULL)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS shlibs_required_pkg ON shlibs_required (pkg)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS shlibs_required_name ON shlibs_required (name)");

	return (MPORT_OK);
}

/* trigger settings (see triggers.c) */
static int
mport_upgrade_master_schema_15to16(sqlite3 *db)
{
	RUN_SQL(db,
	    "INSERT OR IGNORE INTO settings VALUES (\"" MPORT_SETTING_TRIGGERS_ENABLE
	    "\", \"yes\")");
	RUN_SQL(db,
	    "INSERT OR IGNORE INTO settings VALUES (\"" MPORT_SETTING_TRIGGERS_DIR
	    "\", \"" MPORT_TRIGGERS_DIR_DEFAULT "\")");

	return (MPORT_OK);
}

static int
create_config_schema(/*@notnull@*/ sqlite3 *db)
{
	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS config_files (path TEXT PRIMARY KEY NOT NULL, "
	    "pkg TEXT NOT NULL, pristine BLOB NOT NULL, ancestor BLOB, candidate TEXT)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS config_files_pkg ON config_files(pkg)");
	return MPORT_OK;
}

int
mport_generate_master_schema(sqlite3 *db)
{

	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS packages (pkg text NOT NULL, version text NOT NULL, origin text NOT NULL, prefix text NOT NULL, lang text, options text, status text default 'dirty', comment text, os_release text NOT NULL default '1.0', cpe text, locked int NOT NULL default '0', deprecated text default '', expiration_date int64 NOT NULL default '0', no_provide_shlib int default '0', flavor text default '', automatic int default '0', install_date int64 NOT NULL default '0', type int NOT NULL default '0', flatsize int64 NOT NULL default '0')");
	RUN_SQL(db, "CREATE UNIQUE INDEX IF NOT EXISTS packages_pkg ON packages (pkg)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS packages_origin ON packages (origin)");

	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS depends (pkg text NOT NULL, depend_pkgname text NOT NULL, depend_pkgversion text, depend_port text NOT NULL)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS depends_pkg ON depends (pkg)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS depends_dependpkgname ON depends (depend_pkgname)");

	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS log (pkg text NOT NULL, version text NOT NULL, date int NOT NULL, msg text NOT NULL)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS log_pkg ON log (pkg, version)");

	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS assets (pkg text NOT NULL, type int NOT NULL, data text, checksum text, owner text, grp text, mode text)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS assets_pkg ON assets (pkg)");

	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS categories (pkg text NOT NULL, category text NOT NULL)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS categories_pkg ON categories (pkg, category)");

	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS conflicts (pkg text NOT NULL, conflict_pkg text NOT NULL, conflict_version text NOT NULL)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS conflicts_pkg ON conflicts (pkg, conflict_pkg)");

	RUN_SQL(db, "CREATE TABLE IF NOT EXISTS settings (name text NOT NULL, val text NOT NULL)");
	RUN_SQL(db, "CREATE UNIQUE INDEX IF NOT EXISTS settings_name_unique ON settings (name)");

	RUN_SQL(db,
	    "INSERT OR IGNORE INTO settings VALUES (\"" MPORT_SETTING_HANDLE_RC_SCRIPTS
	    "\", \"yes\")");
	RUN_SQL(db,
	    "INSERT OR IGNORE INTO settings VALUES (\"" MPORT_SETTING_REPO_AUTOUPDATE
	    "\", \"yes\")");
	RUN_SQL(db,
	    "INSERT OR IGNORE INTO settings VALUES (\"" MPORT_SETTING_TRIGGERS_ENABLE
	    "\", \"yes\")");
	RUN_SQL(db,
	    "INSERT OR IGNORE INTO settings VALUES (\"" MPORT_SETTING_TRIGGERS_DIR
	    "\", \"" MPORT_TRIGGERS_DIR_DEFAULT "\")");

	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS annotation (pkg text NOT NULL, tag TEXT NOT NULL, val TEXT NOT NULL, PRIMARY KEY (pkg, tag))");
	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS shlibs_provided (pkg text NOT NULL, name text NOT NULL)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS shlibs_provided_pkg ON shlibs_provided (pkg)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS shlibs_provided_name ON shlibs_provided (name)");
	RUN_SQL(db,
	    "CREATE TABLE IF NOT EXISTS shlibs_required (pkg text NOT NULL, name text NOT NULL)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS shlibs_required_pkg ON shlibs_required (pkg)");
	RUN_SQL(db, "CREATE INDEX IF NOT EXISTS shlibs_required_name ON shlibs_required (name)");

	if (create_config_schema(db) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	return mport_set_database_version(db);
}
