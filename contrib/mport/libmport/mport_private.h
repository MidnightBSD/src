/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2011, 2013, 2015, 2021-2026 Lucas Holt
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
 *
 */

#ifndef _MPORT_PRIV_H_
#define _MPORT_PRIV_H_

#ifdef DEBUG
#include <err.h>
#define DIAG(fmt, args...) warnx(fmt, ##args);
#else
#define DIAG(args...)
#endif

#if defined(__MidnightBSD__)
#include <osreldate.h>
#include <ohash.h>
#else
struct ohash_info { };

struct ohash { };
#endif
#include <sqlite3.h>
#include <ucl.h>
#include <zstd.h>

#include <tllist.h>

#define MPORT_PUBLIC_API

#define MPORT_MASTER_VERSION 17
#define MPORT_BUNDLE_VERSION 6
#define MPORT_BUNDLE_VERSION_STR "6"
#define MPORT_BUNDLE_CONFIG_VERSION 7
#define MPORT_VERSION "2.8.10"

#define MPORT_SETTING_MIRROR_REGION "mirror_region"
#define MPORT_SETTING_TARGET_OS "target_os"

/* precondition checking */
/* how long to wait for another process's registry lock, in milliseconds */
#define MPORT_DB_BUSY_TIMEOUT_MS 10000

#define MPORT_PRECHECK_INSTALLED 1
#define MPORT_PRECHECK_DEPENDS 2
#define MPORT_PRECHECK_CONFLICTS 4
#define MPORT_PRECHECK_UPGRADEABLE 8
#define MPORT_PRECHECK_OS 16
#define MPORT_PRECHECK_MOVED 32
#define MPORT_PRECHECK_DEPRECATED 64
#define MPORT_PRECHECK_FILE_CONFLICTS 128
#define MPORT_PRECHECK_BUNDLE_OS 256
#define MPORT_PRECHECK_PROTECTED_FILES 512
int mport_check_preconditions(mportInstance *, mportPackageMeta *, long);
int mport_check_mutation_type(
    /*@notnull@*/ mportInstance *, /*@notnull@*/ const mportPackageMeta *);

/* Managed configuration */
#define MPORT_CONFIG_MAX 1048576
int mport_config_merge(const char *, size_t, const char *, size_t, const char *, size_t,
    /*@out@*/ char **, /*@out@*/ size_t *);
void mport_system_link_digest(/*@notnull@*/ const char *, /*@out@*/ char *);
int mport_config_path(/*@notnull@*/ const char *, /*@notnull@*/ const char *,
    /*@out@*/ char *, size_t);
int mport_config_cleanup(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *, bool);
int mport_config_verify(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *);
int mport_config_resolve(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *);
int mport_system_upgrade(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *,
    /*@notnull@*/ const char *, /*@notnull@*/ const char *, bool, bool);
int mport_system_upgrade_bootenv(/*@notnull@*/ char *, /*@notnull@*/ const char *,
    /*@notnull@*/ const char *, /*@notnull@*/ const char *, mportVerbosity);

int mport_system_upgrade_ufs(/*@notnull@*/ mportInstance *, /*@null@*/ const char *,
    /*@null@*/ const char *, /*@null@*/ const char *);
int mport_system_upgrade_ufs_resolve(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *);

/* schema */
int mport_generate_master_schema(sqlite3 *);
int mport_generate_stub_schema(mportInstance *, sqlite3 *);
int mport_bundle_set_format(/*@notnull@*/ sqlite3 *);
int mport_upgrade_master_schema(sqlite3 *, int);

/* instance */
int mport_get_database_version(sqlite3 *);
/* file:<path>?immutable=1 for a registry that can only be read; free with free() */
/*@null@*/ /*@only@*/ char *mport_registry_immutable_uri(/*@notnull@*/ /*@observer@*/ const char *);
int mport_set_database_version(sqlite3 *);

/* Various database convenience functions */
int mport_attach_stub_db(sqlite3 *, const char *);
int mport_detach_stub_db(sqlite3 *);
int mport_db_harden(sqlite3 *);
int mport_db_do(sqlite3 *, const char *, ...);
int mport_db_prepare(sqlite3 *, sqlite3_stmt **, const char *, ...);
int mport_db_count(sqlite3 *, int *, const char *, ...);

/* pkgmeta */
int mport_pkgmeta_read_stub(mportInstance *, mportPackageMeta ***);
int mport_pkgmeta_logevent(mportInstance *, mportPackageMeta *, const char *);
mportPackageMeta **mport_pkgmeta_sort_dependencies(mportInstance *, mportPackageMeta **, int, bool);

/* Service */
typedef enum { SERVICE_START, SERVICE_STOP } service_action_t;
int mport_start_stop_service(mportInstance *mport, mportPackageMeta *pack, service_action_t action);

/* cbs / color */
bool mport_is_color_terminal(void);
bool mport_is_terminal(void);

/* Age verification */
bool mport_is_age_verified(mportInstance *mport, mportPackageMeta *pack);
bool mport_age_bracket_allows(/*@notnull@*/ const int *bracket, int required_age)
    /*@requires maxRead(bracket) >= 1@*/;
int mport_stub_annotation_get(
    mportInstance *mport, const char *tag, /*@out@*/ /*@null@*/ char **annotation);

/* Utils */
bool mport_starts_with(const char *, const char *);
char *mport_hash_file(const char *);
int mport_same_file_contents(const char *, const char *, bool *);
int mport_verify_hash_fd(int, /*@notnull@*/ const char *);
char *mport_extract_hash_from_file(const char *);
int mport_copy_file(const char *, const char *);
int mport_copy_fd(int, int);
uid_t mport_get_uid(const char *);
gid_t mport_get_gid(const char *);
char *mport_directory(const char *path);
int mport_rmtree(const char *);
int mport_mkdir(const char *);
int mport_mkdirp(char *, mode_t);
int mport_removeflags(const char *, const char *);
int mport_rmdir(const char *, int);
bool mport_is_system_mtree_dir(const char *);
int mport_build_infrastructure_path(
    mportInstance *, mportPackageMeta *, const char *, bool, char *, size_t);
int mport_chdir(mportInstance *, const char *);
int mport_xsystem(mportInstance *, const char *, ...);
int mport_exec_linux_ldconfig(mportInstance *, const char *);
int mport_exec_glib_compile_schemas(mportInstance *, const char *);
int mport_exec_indexinfo(mportInstance *, const char *);
int mport_exec_kldxref(mportInstance *, const char *);
int mport_run_asset_exec(mportInstance *, const char *, const char *, const char *);
void mport_free_vec(void *);
int mport_decompress_zstd(const char *, const char *);
int mport_shell_register(const char *);
int mport_shell_unregister(const char *);
int mport_shell_unregister_file(const char *, const char *);
int mport_touch(const char *);
/*@null@*/ /*@observer@*/ const char *mport_tool_path(
    /*@null@*/ const char *, const char *, /*@out@*/ char *, size_t);
int mport_ldconfig_restart(mportInstance *);
char *mport_str_remove(const char *str, const char ch);
time_t mport_get_time(void);
bool mport_check_answer_bool(char *answer);
int mport_count_spaces(const char *str);
char *mport_tokenize(char **args);
char *mport_get_osreleasedate(void);
int mport_index_select_pkgname(
    mportInstance *, const char *, const char *, mportIndexEntry ***, mportIndexEntry **);
int mport_index_resolve_default_pkgname(/*@notnull@*/ mportInstance *,
    /*@notnull@*/ const char *, /*@out@*/ char **);
void mport_index_moved_entry_free_vec(mportIndexMovedEntry **);

enum parse_states {
	START,
	ORDINARY_TEXT,
	OPEN_SINGLE_QUOTES,
	IN_SINGLE_QUOTES,
	OPEN_DOUBLE_QUOTES,
	IN_DOUBLE_QUOTES,
};

/* Mport Bundle (a file containing packages) */
typedef struct {
	struct archive *archive;
	char *filename;
	struct links_table *links;
} mportBundleWrite;

typedef struct {
	struct archive *archive;
	char *filename;
	char *tmpdir;
	struct archive_entry *firstreal;
	short stub_attached;
	bool system; /* secure payload extraction for system transactions */
	int archive_fd; /* close-on-exec duplicate handed to libarchive; -1 if none */
} mportBundleRead;

int mport_config_install(/*@notnull@*/ mportInstance *, /*@notnull@*/ mportBundleRead *,
    /*@notnull@*/ struct archive_entry *, /*@notnull@*/ const char *, /*@notnull@*/ const char *,
    /*@notnull@*/ const mportAssetListEntry *, bool);

mportBundleWrite *mport_bundle_write_new(void);
int mport_bundle_write_init(mportBundleWrite *, const char *);
int mport_bundle_write_finish(mportBundleWrite *);
int mport_bundle_write_add_file(mportBundleWrite *, const char *, const char *);
int mport_bundle_write_add_entry(mportBundleWrite *, mportBundleRead *, struct archive_entry *);

/*@null@*/ mportBundleRead *mport_bundle_read_new(void);
int mport_bundle_read_init(mportBundleRead *, const char *);
int mport_bundle_read_init_fd(/*@notnull@*/ mportBundleRead *, int);
int mport_bundle_read_finish(mportInstance *, mportBundleRead *);
int mport_bundle_read_prep_for_install(mportInstance *, mportBundleRead *);
int mport_bundle_read_extract_metafiles(mportBundleRead *, char **);
int mport_bundle_read_next_entry(mportBundleRead *, struct archive_entry **);
int mport_bundle_read_extract_next_file(mportBundleRead *, struct archive_entry *);
int mport_bundle_read_install_pkg(
    mportInstance *, mportBundleRead *, mportPackageMeta *, /*@null@*/ const char *);
int mport_bundle_read_update_pkg(mportInstance *, mportBundleRead *, mportPackageMeta *);

int mport_install_depends(mportInstance *, const char *, const char *, mportAutomatic);
int mport_install_dependency(mportInstance *, const char *, const char *);
bool mport_allow_old_release_env(void);
bool mport_pkgmeta_is_stale_release(mportInstance *, const mportPackageMeta *);

/* shared library analysis at package creation (shlib.c) */
bool mport_is_linux_elf(/*@notnull@*/ /*@observer@*/ const char *, bool in_linux_tree);
#define MPORT_SHLIB_NATIVE 0
#define MPORT_SHLIB_COMPAT_32 1
#define MPORT_SHLIB_LINUX 2
#define MPORT_SHLIB_NFLAGS 4
typedef struct mport_shlib_scan mportShlibScan;
/*@null@*/ /*@only@*/ mportShlibScan *mport_shlib_scan_new(void);
void mport_shlib_scan_free(/*@null@*/ /*@only@*/ mportShlibScan *);
int mport_shlib_scan_file(/*@null@*/ mportShlibScan *, /*@notnull@*/ const char *,
    /*@notnull@*/ const char *);
int mport_shlib_scan_finish(/*@null@*/ mportShlibScan *, /*@null@*/ mportPackageMeta *);
int mport_shlibs_register(mportInstance *, mportPackageMeta *);
int mport_shlibs_superseded(mportInstance *, const char *, const char *);
int mport_shlibs_warn_missing(mportInstance *, mportPackageMeta *);
int mport_shlibs_load(mportInstance *, mportPackageMeta *);
int mport_upgrade_master_schema_14to15(sqlite3 *);
int mport_shlib_analyse_elf(/*@notnull@*/ const char *, /*@out@*/ char **, /*@out@*/ int *,
    /*@notnull@*/ stringlist_t *);
int mport_shlib_analyse_elf_for(int, /*@notnull@*/ const char *, /*@out@*/ char **,
    /*@out@*/ int *, /*@notnull@*/ stringlist_t *);
int mport_abi_file_read(/*@notnull@*/ const char *, /*@null@*/ /*@out@*/ char **,
    /*@null@*/ /*@out@*/ uint32_t *, /*@null@*/ /*@out@*/ int *,
    /*@null@*/ /*@out@*/ const char **);
/*@null@*/ /*@observer@*/ const char *mport_arch_from_elf_machine(unsigned int);
#if defined(__LP64__)
#define MPORT_HOST_ELFCLASS ELFCLASS64
#else
#define MPORT_HOST_ELFCLASS ELFCLASS32
#endif
/*@null@*/ /*@only@*/ char *mport_shlib_name_with_flags(/*@notnull@*/ const char *, int);
int mport_install_primative_fd(
    /*@notnull@*/ mportInstance *, int, /*@null@*/ const char *, mportAutomatic);
int mport_update_down(mportInstance *, mportPackageMeta *, struct ohash_info *, struct ohash *);

/* version compare functions */
void mport_version_cmp_sqlite(sqlite3_context *, int, sqlite3_value **);
int mport_version_require_check(const char *, const char *);

int mport_pkg_message_display(
    mportInstance *, mportPackageMeta *, pkg_message_t, /*@null@*/ const char *);
int mport_pkg_message_load(mportInstance *, mportPackageMeta *, /*@out@*/ mportPackageMessage **);
int mport_pkg_message_from_ucl(
    mportInstance *, /*@null@*/ const ucl_object_t *, mportPackageMessage **);
void mport_pkg_message_free(/*@null@*/ /*@only@*/ mportPackageMessage *);

#define RETURN_CURRENT_ERROR return mport_err_code()
#define MPORT_ERROR_MESSAGE_MAX 1024
#define RETURN_ERROR(code, msg) \
	return mport_set_errx((code), "Error at %s:(%d): %s", __FILE__, __LINE__, (msg))
#define SET_ERROR(code, msg) \
	mport_set_errx((code), "Error at %s:(%d): %s", __FILE__, __LINE__, (msg))
#define RETURN_ERRORX(code, fmt, args...) \
	return mport_set_errx((code), "Error at %s:(%d): " fmt, __FILE__, __LINE__, ##args)
#define SET_ERRORX(code, fmt, args...) \
	mport_set_errx((code), "Error at %s:(%d): " fmt, __FILE__, __LINE__, ##args)
int mport_set_err(int, const char *);
int mport_set_errx(int, const char *, ...);

/* Infrastructure files */
#define MPORT_STUB_DB_FILE "+CONTENTS.db"
#define MPORT_STUB_INFRA_DIR "+INFRASTRUCTURE"
#define MPORT_MTREE_FILE "mtree"
#define MPORT_INSTALL_FILE "pkg-install"
#define MPORT_DEINSTALL_FILE "pkg-deinstall"
#define MPORT_MESSAGE_FILE "pkg-message"
#define MPORT_LUA_PRE_INSTALL_FILE "pkg-pre-install.lua"
#define MPORT_LUA_POST_INSTALL_FILE "pkg-post-install.lua"
#define MPORT_LUA_PRE_DEINSTALL_FILE "pkg-pre-deinstall.lua"
#define MPORT_LUA_POST_DEINSTALL_FILE "pkg-post-deinstall.lua"

/* Instance files */
#define MPORT_INST_DIR "/var/db/mport"
#define MPORT_MASTER_DB_FILE MPORT_INST_DIR "/master.db"
#define MPORT_INST_INFRA_DIR MPORT_INST_DIR "/infrastructure"
#define MPORT_INDEX_COMPRESS_EXT ".zst"
#define MPORT_INDEX_FILE_NAME "index.db"
#define MPORT_INDEX_FILE_SOURCE MPORT_INDEX_FILE_NAME MPORT_INDEX_COMPRESS_EXT
#define MPORT_INDEX_FILE MPORT_INST_DIR "/" MPORT_INDEX_FILE_NAME
#define MPORT_INDEX_FILE_COMPRESSED \
	MPORT_INST_DIR "/" MPORT_INDEX_FILE_NAME MPORT_INDEX_COMPRESS_EXT
#define MPORT_INDEX_FILE_HASH \
	MPORT_INST_DIR "/" MPORT_INDEX_FILE_NAME MPORT_INDEX_COMPRESS_EXT ".sha256"
#define MPORT_FETCH_STAGING_DIR MPORT_INST_DIR "/downloads"

#define MPORT_INSTALL_MEDIA_DIR "/packages"
#define MPORT_INSTALL_MEDIA_INDEX_FILE MPORT_INSTALL_MEDIA_DIR "/" MPORT_INDEX_FILE_NAME

#if defined(__i386__)
#define MPORT_ARCH "i386"
#elif defined(__amd64__)
#define MPORT_ARCH "amd64"
#elif defined(__aarch64__)
#define MPORT_ARCH "aarch64"
#elif defined(__riscv) && __riscv_xlen == 64
#define MPORT_ARCH "riscv64"
#else
#error "Unable to detect arch!"
#endif

#if __MidnightBSD_version >= 402000
#define MPORT_OSVERSION "4.2"
#elif __MidnightBSD_version >= 401000
#define MPORT_OSVERSION "4.1"
#elif __MidnightBSD_version >= 400000
#define MPORT_OSVERSION "4.0"
#elif __MidnightBSD_version >= 302000
#define MPORT_OSVERSION "3.2"
#elif __MidnightBSD_version >= 301000
#define MPORT_OSVERSION "3.1"
#elif __MidnightBSD_version >= 300000
#define MPORT_OSVERSION "3.0"
#elif defined(__linux__)
#define MPORT_OSVERSION "linux"
#else
#error "libmport only supports MidnightBSD versions 3.0 and above."
#endif

/* fetch stuff */
#define MPORT_URL_PATH MPORT_ARCH "/" MPORT_OSVERSION
#define MPORT_INDEX_URL_PATH MPORT_URL_PATH "/" MPORT_INDEX_FILE_NAME MPORT_INDEX_COMPRESS_EXT
#define MPORT_BOOTSTRAP_INDEX_URL "https://index.mport.midnightbsd.org/"
#define MPORT_SECURITY_URL "https://sec.midnightbsd.org"

int mport_fetch_index(mportInstance *);
int mport_fetch_bootstrap_index(mportInstance *);
char *mport_fetch_cves(mportInstance *mport, char *cpe);

/* audit */
int mport_audit_report(/*@notnull@*/ mportInstance *, /*@notnull@*/ mportPackageMeta *,
    /*@notnull@*/ const char *, bool, /*@out@*/ /*@null@*/ char **);

/* a few index things */
int mport_index_get_mirror_list(mportInstance *, char ***, int *);
char *mport_index_file_path(void);

/* script things */
int get_socketpair(int *);
int mport_script_run_child(mportInstance *, int, int *, int, const char *);

#define MPORT_CHECK_FOR_INDEX(mport, func)           \
	if (!(mport->flags & MPORT_INST_HAVE_INDEX)) \
		RETURN_ERRORX(MPORT_ERR_FATAL, "Attempt to use %s before loading index.", (func));
#define MPORT_DAY (3600 * 24)
#define MPORT_MAX_INDEX_AGE (MPORT_DAY * 7) /* one week */
#define MPORT_SETTING_INDEX_LAST_CHECKED "index_last_check"
#define MPORT_SETTING_REPO_AUTOUPDATE "index_autoupdate"
#define MPORT_SETTING_REPO_AUTOUPDATE_LEGACY "REPO_AUTOUPDATE"
#define MPORT_SETTING_HANDLE_RC_SCRIPTS "handle_rc_scripts"
#define MPORT_SETTING_TRIGGERS_ENABLE "triggers_enable"
#define MPORT_SETTING_TRIGGERS_DIR "triggers_dir"
/* whitespace separated; the ports tree installs USES=trigger files into the second */
#define MPORT_TRIGGERS_DIR_DEFAULT "/usr/share/mport/triggers /usr/local/share/pkg/triggers"

/* Binaries we use */
#define MPORT_MTREE_BIN "/usr/sbin/mtree"
#define MPORT_CHROOT_BIN "/usr/sbin/chroot"
#define MPORT_MAKE_BIN "/usr/bin/make"
#define MPORT_SYSRC_BIN "/usr/sbin/sysrc"
#define MPORT_SERVICE_BIN "/usr/sbin/service"
#define MPORT_KLDLOAD_BIN "/sbin/kldload"
#define MPORT_KLDXREF_BIN "/usr/sbin/kldxref"
#define MPORT_SETFACL_BIN "/bin/setfacl"
/* statically linked fallbacks for the above; see mport_tool_path() */
#define MPORT_RESCUE_DIR "/rescue"

#define MPORT_URL_MAX 512

#endif /* _MPORT_PRIV_H_ */
