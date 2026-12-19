/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2010-2018, 2021, 2026 Lucas Holt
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
#include <sys/file.h>
#include <sys/sysctl.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <sysexits.h>
#include <unistd.h>
#include <err.h>
#include <locale.h>
#include <getopt.h>
#include <mport.h>
#include <mport_private.h>
#include <libutil.h>

static void usage(void);
static int system_upgrade_command(mportInstance *, int, char *const *);

/*
 * Every subcommand parses its own options with getopt(3) over the argument
 * vector that remains after the global options.  getopt keeps its position
 * in optind (and, on BSD, internal state that optreset clears), so it must
 * be restarted first: after a global option such as -U, optind already
 * points past the subcommand's arguments and the parse comes up empty.
 */
static void reset_getopt(void);

static void show_version(/*@null@*/ mportInstance *, int);

static int loadIndex(/*@notnull@*/ mportInstance *);
static int version_list(/*@notnull@*/ mportInstance *, /*@null@*/ const char *, char, char, int,
    /*@notnull@*/ char *const *);
static int version_print(/*@notnull@*/ mportInstance *, /*@null@*/ const char *,
    /*@notnull@*/ mportPackageMeta *, char, char);

static /*@only@*/ mportIndexEntry **lookupIndex(
    /*@notnull@*/ mportInstance *, /*@notnull@*/ const char *);

static int add(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *filename,
    mportAutomatic automatic);
static int install(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *, mportAutomatic);
static void print_ports_install_hint(/*@notnull@*/ const char *);
static int reinstall_dependents(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *);
static int reinstall_dependents_impl(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *,
    /*@notnull@*/ /*@out@*/ char ***, /*@notnull@*/ /*@out@*/ size_t *,
    /*@notnull@*/ /*@out@*/ size_t *);

static int cpeList(/*@notnull@*/ mportInstance *);
static int cpeGet(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName);
static int purlList(/*@notnull@*/ mportInstance *);
static int purlGet(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName);

static int configList(/*@notnull@*/ mportInstance *);
static int configGet(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *);
static char *configDerived(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *);

static int configSet(
    /*@notnull@*/ mportInstance *, /*@notnull@*/ const char *, /*@notnull@*/ const char *);

static int delete(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *);

static int deleteMany(
    /*@notnull@*/ mportInstance *mport, int argc, /*@notnull@*/ char *argv[], bool skipFirst);

static int deleteAll(/*@notnull@*/ mportInstance *);

static int info(/*@notnull@*/ mportInstance *, /*@null@*/ const char *);

static int search(/*@notnull@*/ mportInstance *, /*@null@*/ char **);
static int query(/*@notnull@*/ mportInstance *, int, /*@notnull@*/ char *[]);

static int stats(/*@notnull@*/ mportInstance *mport);

static int clean(/*@notnull@*/ mportInstance *);

static int verify(/*@notnull@*/ mportInstance *);
static int verify_many(
    /*@notnull@*/ mportInstance *mport, int argc, /*@notnull@*/ char *argv[], bool skipFirst);

static int lock(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *);

static int unlock(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *);

static int which(/*@notnull@*/ mportInstance *, /*@null@*/ const char *, bool);
static int info_shlibs(/*@notnull@*/ mportInstance *, /*@null@*/ const char *, int, int);
static int shlib(/*@notnull@*/ mportInstance *, /*@null@*/ const char *, bool, bool);

static int audit(/*@notnull@*/ mportInstance *, bool);

static int audit_package(/*@notnull@*/ mportInstance *, /*@notnull@*/ const char *, bool);


static mportPackageMeta **lookup_package(
    /*@notnull@*/ mportInstance *mport, /*@null@*/ const char *packageName);

static int annotate_show(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName,
    /*@notnull@*/ const char *tagName);
static int annotate_list(/*@notnull@*/ mportInstance *mport, /*@null@*/ const char *tagName);
static int annotate_delete(/*@notnull@*/ mportInstance *mport,
    /*@notnull@*/ const char *packageName, /*@notnull@*/ const char *tagName);
static int annotate_add(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName,
    /*@notnull@*/ const char *tagName, /*@notnull@*/ const char *tagValue);

/* SPLINT_SKIP_FILE: Splint cannot parse/model this CLI file's existing callback and C99 declaration
 * patterns. */
/* Splint cannot parse/model this CLI file's existing callback and vector ownership patterns. */
/*@ignore@*/
static int
updateMany(mportInstance *mport, int argc, char **argv)
{
	mportPackageMeta **packs = NULL;
	mportPackageMeta **flat_packs = NULL;
	mportPackageMeta **sorted_packs = NULL;
	mportPackageMeta ***results;
	int package_count = 0;
	int resultCode = MPORT_OK;
	int flat_idx = 0;
	int tempResultCode;
	int i;

	results = calloc((size_t)argc, sizeof(mportPackageMeta **));
	if (results == NULL) {
		warnx("Out of memory");
		return MPORT_ERR_FATAL;
	}

	if (argc > 1 && strchr(argv[1], '*') != NULL) {
		char *pkg = mport_string_replace(argv[1], "*", "%");
		if (pkg == NULL) {
			warnx("Out of memory");
			free(results);
			return (MPORT_ERR_FATAL);
		}
		if (mport_pkgmeta_search_master(mport, &results[0], "pkg like %Q", pkg) !=
		    MPORT_OK) {
			warnx("%s", mport_err_string());
			free(pkg);
			free(results);
			return (MPORT_ERR_FATAL);
		}
		free(pkg);
		if (results[0] == NULL) {
			warnx("No packages installed matching '%s'", argv[1]);
			free(results);
			return (MPORT_ERR_FATAL);
		}
		packs = results[0];
		while (*packs != NULL) {
			package_count++;
			packs++;
		}
	} else {
		for (i = 1; i < argc; i++) {
			results[i - 1] = lookup_package(mport, argv[i]);
			if (results[i - 1] != NULL) {
				packs = results[i - 1];
				while (*packs != NULL) {
					package_count++;
					packs++;
				}
			} else {
				warnx("Package %s is not installed. Skipping update.", argv[i]);
			}
		}
	}

	if (package_count == 0) {
		for (i = 0; i < argc; i++)
			if (results[i] != NULL)
				mport_pkgmeta_vec_free(results[i]);
		free(results);
		return MPORT_OK;
	}

	flat_packs = calloc((size_t)package_count, sizeof(mportPackageMeta *));
	if (flat_packs == NULL) {
		warnx("Out of memory");
		resultCode = MPORT_ERR_FATAL;
		goto cleanup;
	}

	for (i = 0; i < argc; i++) {
		if (results[i] == NULL)
			continue;
		packs = results[i];
		while (*packs != NULL) {
			if (flat_idx < package_count) {
				flat_packs[flat_idx++] = *packs;
			}
			packs++;
		}
	}

	if (flat_idx != package_count) {
		warnx("Warning: package count mismatch during update (%d != %d)", flat_idx,
		    package_count);
		package_count = flat_idx;
	}

	sorted_packs = mport_pkgmeta_sort_dependencies(mport, flat_packs, package_count, true);
	if (sorted_packs == NULL) {
		resultCode = MPORT_ERR_FATAL;
		free(flat_packs);
		goto cleanup;
	}

	for (i = 0; i < package_count; i++) {
		tempResultCode = mport_update(mport, sorted_packs[i]->name);
		if (tempResultCode != MPORT_OK) {
			resultCode = tempResultCode;
			mport_call_msg_cb(mport, "Error updating package %s: %s",
			    sorted_packs[i]->name, mport_err_string());
		}
	}

	free(flat_packs);
	free(sorted_packs);

cleanup:
	for (i = 0; i < argc; i++) {
		if (results[i] != NULL)
			mport_pkgmeta_vec_free(results[i]);
	}

	free(results);
	return (resultCode);
}
int
main(int argc, char *argv[])
{
	char *flag = NULL, *buf = NULL;
	mportInstance *mport;
	int resultCode = MPORT_ERR_FATAL;
	int tempResultCode;
	int i;
	char **searchQuery;
	signed char ch;
	const char *chroot_path = NULL;
	const char *outputPath = NULL;
	int version = 0;
	int noIndex = 0;
	int registry_lock = -1;
	bool quiet = false;
	bool verbose = false;
	bool force = false;
	bool brief = false;
	bool allowOldRelease = false;

	struct option longopts[] = {
		{ "allow-old-release", no_argument, NULL, 'O' },
		{ "no-index", no_argument, NULL, 'U' },
		{ "verbose", no_argument, NULL, 'V' },
		{ "brief", no_argument, NULL, 'b' },
		{ "chroot", required_argument, NULL, 'c' },
		{ "force", no_argument, NULL, 'f' },
		{ "help", no_argument, NULL, 'h' },
		{ "output", required_argument, NULL, 'o' },
		{ "quiet", no_argument, NULL, 'q' },
		{ "version", no_argument, NULL, 'v' },
		{ NULL, 0, NULL, 0 },
	};

	if (argc < 2)
		usage();

	if (setenv("POSIXLY_CORRECT", "1", 1) == -1)
		err(EXIT_FAILURE, "setenv() failed");

	setlocale(LC_ALL, "");

	while ((ch = getopt_long(argc, argv, "+c:o:bfhqUVv", longopts, NULL)) != -1) {
		switch (ch) {
		case 'O':
			allowOldRelease = true;
			break;
		case 'U':
			noIndex++;
			break;
		case 'V':
			verbose = true;
			break;
		case 'b':
			brief = true;
			break;
		case 'c':
			chroot_path = optarg;
			break;
		case 'f':
			force = true;
			break;
		case 'h':
			usage();
			break;
		case 'o':
			outputPath = optarg;
			break;
		case 'q':
			quiet = true;
			break;
		case 'v':
			version++;
			break;
		default:
			errx(EXIT_FAILURE, "Invalid argument provided");
			break;
		}
	}
	argc -= optind;
	argv += optind;

	bool system_command = argc > 0 && strcmp(argv[0], "system-upgrade") == 0;
	bool ufs_kernel = system_command && argc > 1 && strcmp(argv[1], "--ufs-kernel") == 0;
	bool ufs_world = system_command && argc > 1 && strcmp(argv[1], "--ufs-world") == 0;
	bool ufs_resolve = system_command && argc > 1 && strcmp(argv[1], "--ufs-resolve") == 0;
	bool ufs_command = ufs_kernel || ufs_world || ufs_resolve;
	if (system_command) {
		int jailed = 0;
		size_t len = sizeof(jailed);
		if (geteuid() != 0)
			errx(EXIT_FAILURE, "system-upgrade requires root");
		if (argc > 1 && strcmp(argv[1], "--boot-environment") == 0) {
			if (chroot_path != NULL || argc != 6)
				errx(EXIT_FAILURE,
				    "Usage: system-upgrade --boot-environment name catalog signature key");
			if (mport_system_upgrade_bootenv(argv[2], argv[3], argv[4], argv[5],
				mport_verbosity(quiet, verbose, brief)) != MPORT_OK)
				errx(EXIT_FAILURE, "%s", mport_err_string());
			return EXIT_SUCCESS;
		}
		if (ufs_command &&
		    (chroot_path != NULL ||
			argc !=
			    (ufs_kernel		? 5 :
				    ufs_resolve ? 3 :
						  2)))
			errx(EXIT_FAILURE, "Invalid arguments for system-upgrade %s", argv[1]);
		if (!ufs_command && chroot_path == NULL &&
		    (sysctlbyname("security.jail.jailed", &jailed, &len, NULL, 0) == -1 || !jailed))
			errx(EXIT_FAILURE,
			    "system-upgrade requires a jail or -c with an inactive target root");
		noIndex = 1;
	}

	if (chroot_path != NULL) {
		if (system_command) {
			struct stat current, target;
			int fd = open(chroot_path, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
			if (fd == -1 || fstat(fd, &target) == -1 || stat("/", &current) == -1)
				err(EXIT_FAILURE, "open system update target");
			if (current.st_dev == target.st_dev && current.st_ino == target.st_ino)
				errx(EXIT_FAILURE,
				    "system-upgrade requires an inactive target root");
			if (fchdir(fd) == -1 || chroot(".") == -1)
				err(EXIT_FAILURE, "chroot failed");
			close(fd);
		} else if (chroot(chroot_path) == -1) {
			err(EXIT_FAILURE, "chroot failed");
		}
		if (chdir("/") == -1) {
			err(EXIT_FAILURE, "chdir failed");
		}
	}

	mport = mport_instance_new();
	if (mport == NULL)
		errx(1, "Out of memory.");

	if (mport_instance_init(mport, NULL, outputPath, noIndex != 0,
		mport_verbosity(quiet, verbose, brief)) != MPORT_OK) {
		errx(1, "%s", mport_err_string());
	}
	mport->force = force;
	if (allowOldRelease)
		mport->allowOldRelease = true;

	if (version == 1) {
		show_version(mport, version);
		mport_instance_free(mport);
		exit(EXIT_SUCCESS);
	}

	const char *cmd = argv[0];

	if (cmd == NULL)
		usage();

	/* Commands that change the registry, the index or the package files
	 * would fail inside a write transaction on a registry this user cannot
	 * write; refuse them up front with one clear message.  annotate,
	 * config, mirror and verify check their modifying forms below. */
	static const char *const write_commands[] = { "add", "install", "delete", "update",
		"upgrade", "autoremove", "deleteall", "clean", "index", "import", "lock",
		"unlock" };
	for (size_t w = 0; w < sizeof(write_commands) / sizeof(write_commands[0]); w++) {
		if (strcmp(cmd, write_commands[w]) != 0)
			continue;
		if (mport_require_writable(mport) != MPORT_OK)
			errx(1, "%s", mport_err_string());
		registry_lock = open(MPORT_INST_DIR, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (registry_lock == -1 || flock(registry_lock, LOCK_SH | LOCK_NB) == -1)
			errx(1, "Cannot lock package registry");
		break;
	}

	if (!strcmp(cmd, "add")) {
		if (argc == 1) {
			mport_instance_free(mport);
			usage();
		}

		int local_argc = argc;
		char *const *local_argv = argv;
		int aflag = 0;

		if (local_argc > 1) {
			int ch2;
			reset_getopt();
			while ((ch2 = getopt(local_argc, local_argv, "Al")) != -1) {
				switch (ch2) {
				case 'A':
					aflag = 1;
					break;
				case 'l':
					/* local only: the named files and nothing else,
					 * like mport.install(1) */
					mport->noDepends = true;
					break;
				}
			}
			local_argc -= optind;
			local_argv += optind;
		}

		mport->noIndex = true;
		mport->offline = true;

		resultCode = MPORT_OK;
		for (i = 0; i < local_argc; i++) {
			tempResultCode = add(
			    mport, local_argv[i], aflag == 1 ? MPORT_AUTOMATIC : MPORT_EXPLICIT);
			if (tempResultCode != 0)
				resultCode = tempResultCode;
		}
	} else if (!strcmp(cmd, "install")) {
		if (argc == 1) {
			mport_instance_free(mport);
			usage();
		}

		int local_argc = argc;
		char *const *local_argv = argv;
		int aflag = 0;
		int rflag = 0;

		if (local_argc > 1) {
			int ch2;
			reset_getopt();
			while ((ch2 = getopt(local_argc, local_argv, "AMry")) != -1) {
				switch (ch2) {
				case 'A':
					aflag = 1;
					break;
				case 'M':
					mport->ignoreMissing = true;
					break;
				case 'r':
					rflag = 1;
					break;
				case 'y':
					setenv("ASSUME_ALWAYS_YES", "1", 1);
					break;
				}
			}
			local_argc -= optind;
			local_argv += optind;
		}

		loadIndex(mport);
		resultCode = MPORT_OK;
		for (i = 0; i < local_argc; i++) {
			tempResultCode = install(
			    mport, local_argv[i], aflag == 1 ? MPORT_AUTOMATIC : MPORT_EXPLICIT);
			if (tempResultCode != 0)
				resultCode = tempResultCode;
			if (tempResultCode == 0 && rflag && mport->force) {
				tempResultCode = reinstall_dependents(mport, local_argv[i]);
				if (tempResultCode != 0)
					resultCode = tempResultCode;
			}
		}
	} else if (!strcmp(cmd, "delete")) {
		if (argc == 1) {
			mport_instance_free(mport);
			usage();
		}
		int local_argc = argc;
		char **local_argv = argv;

		if (local_argc > 1) {
			int ch2;
			reset_getopt();
			while ((ch2 = getopt(local_argc, local_argv, "y")) != -1) {
				switch (ch2) {
				case 'y':
					setenv("ASSUME_ALWAYS_YES", "1", 1);
					break;
				}
			}
			local_argc -= optind;
			local_argv += optind;
		}
		resultCode = deleteMany(mport, local_argc, local_argv, false);
	} else if (!strcmp(cmd, "update")) {
		if (argc == 1) {
			mport_instance_free(mport);
			usage();
		}
		loadIndex(mport);
		resultCode = updateMany(mport, argc, argv);
	} else if (!strcmp(cmd, "download")) {
		loadIndex(mport);
		char *path;
		int aflag = 0;
		int dflag = 0;
		int ch2;

		reset_getopt();
		while ((ch2 = getopt(argc, argv, "ad")) != -1) {
			switch (ch2) {
			case 'a':
				aflag = 1;
				break;
			case 'd':
				dflag = 1;
				break;
			}
		}
		int local_argc = argc - optind;
		char *const *local_argv = argv + optind;

		if (aflag) {
			resultCode = mport_download(mport, NULL, true, false, &path);
		} else {
			resultCode = MPORT_OK;
			for (i = 0; i < local_argc; i++) {
				tempResultCode =
				    mport_download(mport, local_argv[i], false, dflag == 1, &path);
				if (tempResultCode != 0) {
					resultCode = tempResultCode;
				} else if (path != NULL) {
					free(path);
				}
			}
		}
	} else if (!strcmp(cmd, "upgrade")) {
		loadIndex(mport);
		resultCode = mport_upgrade(mport);
	} else if (system_command) {
		if (ufs_kernel)
			resultCode = mport_system_upgrade_ufs(mport, argv[2], argv[3], argv[4]);
		else if (ufs_world)
			resultCode = mport_system_upgrade_ufs(mport, NULL, NULL, NULL);
		else if (ufs_resolve)
			resultCode = mport_system_upgrade_ufs_resolve(mport, argv[2]);
		else
			resultCode = system_upgrade_command(mport, argc, argv);
		if (resultCode != MPORT_OK)
			warnx("%s", mport_err_string());
	} else if (!strcmp(cmd, "annotate")) {
		loadIndex(mport);

		int local_argc = argc;
		char *const *local_argv = argv;
		int Sflag = 0;
		int aflag = 0;
		int Aflag = 0;
		int Dflag = 0;

		if (local_argc > 1) {
			int ch2;
			reset_getopt();
			while ((ch2 = getopt(local_argc, local_argv, "aqADS")) != -1) {
				switch (ch2) {
				case 'S':
					Sflag = 1;
					break;
				case 'q':
					mport->verbosity = MPORT_VQUIET;
					break;
				case 'a':
					aflag = 1;
					break;
				case 'A':
					Aflag = 1;
					break;
				case 'D':
					Dflag = 1;
					break;
				}
			}
			local_argc -= optind;
			local_argv += optind;
		}

		int index = quiet == true ? 2 : 0;
		/* annotate_* require non-NULL args and deref them; only call when
		   the accessed positions are real (in-bounds, non-NULL) args. */
		if ((Aflag || Dflag) && mport_require_writable(mport) != MPORT_OK) {
			warnx("%s", mport_err_string());
			resultCode = mport_err_code();
		} else if (Sflag && aflag && local_argc > 1) {
			resultCode = annotate_list(mport, local_argv[1]);
		} else if (Sflag && !aflag && local_argc > index + 1) {
			resultCode = annotate_show(mport, local_argv[index], local_argv[index + 1]);
		} else if (Dflag && local_argc > 2) {
			resultCode = annotate_delete(mport, local_argv[1], local_argv[2]);
		} else if (Aflag && local_argc > 3) {
			resultCode =
			    annotate_add(mport, local_argv[1], local_argv[2], local_argv[3]);
		} else {
			mport_instance_free(mport);
			usage();
		}
	} else if (!strcmp(cmd, "audit")) {
		loadIndex(mport);
		int rflag = 0;
		int ch2;

		reset_getopt();
		while ((ch2 = getopt(argc, argv, "r")) != -1) {
			switch (ch2) {
			case 'r':
				rflag = 1;
				break;
			}
		}
		int local_argc = argc - optind;
		char *const *local_argv = argv + optind;

		if (local_argc > 0) {
			resultCode = audit_package(mport, local_argv[0], rflag > 0);
		} else {
			resultCode = audit(mport, rflag > 0);
		}
	} else if (!strcmp(cmd, "locks")) {
		/* in-process, so it works without /usr/libexec (rescue) and honors -c */
		mportListPrint opts = { .locks = true };

		resultCode = mport_list_print(mport, &opts);
	} else if (!strcmp(cmd, "import")) {
		if (argc > 1) {
			loadIndex(mport);
			resultCode = mport_import(mport, argv[1]);
		} else {
			usage();
		}
	} else if (!strcmp(cmd, "export")) {
		if (argc > 1) {
			resultCode = mport_export(mport, argv[1]);
		} else {
			usage();
		}
	} else if (!strcmp(cmd, "lock")) {
		if (argc > 1) {
			resultCode = lock(mport, argv[1]);
		} else {
			usage();
		}
	} else if (!strcmp(cmd, "unlock")) {
		if (argc > 1) {
			resultCode = unlock(mport, argv[1]);
		} else {
			usage();
		}
	} else if (!strcmp(cmd, "list")) {
		mportListPrint opts;
		int local_argc = argc;
		char *const *local_argv = argv;
		int ch2;

		memset(&opts, 0, sizeof(opts));

		reset_getopt();
		while ((ch2 = getopt(local_argc, local_argv, "t:")) != -1) {
			switch (ch2) {
			case 't':
				if (mport_type_parse(optarg, &opts.type) != MPORT_OK) {
					warnx("%s", mport_err_string());
					mport_instance_free(mport);
					usage();
				}
				opts.filter_type = true;
				break;
			default:
				mport_instance_free(mport);
				usage();
			}
		}
		local_argc -= optind;
		local_argv += optind;

		if (local_argc > 0) {
			if (!strcmp(local_argv[0], "updates") || !strcmp(local_argv[0], "up")) {
				opts.update = true;
				loadIndex(mport);
			} else if (!strcmp(local_argv[0], "prime")) {
				opts.prime = true;
			} else {
				mport_instance_free(mport);
				usage();
			}
		} else {
			opts.verbose = true;
		}
		resultCode = mport_list_print(mport, &opts);
	} else if (!strcmp(cmd, "info")) {
		int local_argc = argc;
		char *const *local_argv = argv;
		int eflag = 0;
		int bflag = 0;
		int Bflag = 0;

		if (local_argc > 1) {
			int ch2;
			reset_getopt();
			while ((ch2 = getopt(local_argc, local_argv, "Bbe")) != -1) {
				switch (ch2) {
				case 'B':
					Bflag = 1;
					break;
				case 'b':
					bflag = 1;
					break;
				case 'e':
					eflag = 1;
					break;
				}
			}
			local_argc -= optind;
			local_argv += optind;
		}

		if (local_argc < 1) {
			mport_instance_free(mport);
			usage();
		}

		if (eflag) {
			mportPackageMeta **packs = NULL;
			if (mport_pkgmeta_search_master(
				mport, &packs, "LOWER(pkg)=LOWER(%Q)", local_argv[0]) == MPORT_OK &&
			    packs != NULL) {
				mport_pkgmeta_vec_free(packs);
				resultCode = 0;
			} else {
				resultCode = 1;
			}
		} else if (bflag || Bflag) {
			resultCode = info_shlibs(mport, local_argv[0], bflag, Bflag);
		} else {
			loadIndex(mport);
			resultCode = info(mport, local_argv[0]);
		}
	} else if (!strcmp(cmd, "shlib")) {
		int local_argc = argc;
		char *const *local_argv = argv;
		int Pflag = 0;
		int Rflag = 0;

		if (local_argc > 1) {
			int ch2;
			reset_getopt();
			while ((ch2 = getopt(local_argc, local_argv, "PRq")) != -1) {
				switch (ch2) {
				case 'P':
					Pflag = 1;
					break;
				case 'R':
					Rflag = 1;
					break;
				case 'q':
					mport->verbosity = MPORT_VQUIET;
					break;
				}
			}
			local_argc -= optind;
			local_argv += optind;
		}

		if (local_argc < 1 || (Pflag && Rflag)) {
			mport_instance_free(mport);
			usage();
		}

		resultCode = shlib(mport, local_argv[0], Pflag || !Rflag, Rflag || !Pflag);
	} else if (!strcmp(cmd, "index")) {
		resultCode = mport_index_get(mport);
		if (resultCode != MPORT_OK) {
			fprintf(stderr, "Unable to fetch index: %s\n", mport_err_string());
		}
	} else if (!strcmp(cmd, "catalog")) {
		if (argc != 1) {
			mport_instance_free(mport);
			usage();
		}
		loadIndex(mport);
		resultCode = mport_index_print_catalog(mport, stdout);
		if (resultCode != MPORT_OK)
			warnx("%s", mport_err_string());
	} else if (!strcmp(cmd, "search")) {
		loadIndex(mport);
		searchQuery = calloc((size_t)argc, sizeof(char *));
		if (searchQuery == NULL) {
			fprintf(stderr, "calloc failed\n");
			exit(EXIT_FAILURE);
		}
		for (i = 1; i < argc; i++) {
			searchQuery[i - 1] = strdup(argv[i]);
			if (searchQuery[i - 1] == NULL) {
				fprintf(stderr, "strdup failed\n");
				exit(EXIT_FAILURE);
			}
		}
		resultCode = search(mport, searchQuery);
		for (i = 1; i < argc; i++) {
			free(searchQuery[i - 1]);
		}
		free(searchQuery);
	} else if (!strcmp(cmd, "query")) {
		loadIndex(mport);
		resultCode = query(mport, argc, argv);
	} else if (!strcmp(cmd, "shell")) {
		asprintf(&buf, "%s/%s", "/usr/bin", "sqlite3");
		flag = strdup("/var/db/mport/master.db");
		resultCode = execl(buf, "sqlite3", flag, (char *)0);
		free(flag);
		free(buf);
	} else if (!strcmp(cmd, "stats")) {
		loadIndex(mport);
		resultCode = stats(mport);
	} else if (!strcmp(cmd, "clean")) {
		loadIndex(mport);
		resultCode = clean(mport);
	} else if (!strcmp(cmd, "config")) {
		if (argc < 2) {
			mport_instance_free(mport);
			usage();
		}

		if (!strcmp(argv[1], "list")) {
			resultCode = configList(mport);
		} else if (!strcmp(argv[1], "get")) {
			if (argc < 3) {
				mport_instance_free(mport);
				usage();
			}
			resultCode = configGet(mport, argv[2]);
		} else if (!strcmp(argv[1], "set")) {
			if (argc < 4) {
				mport_instance_free(mport);
				usage();
			}
			if (mport_require_writable(mport) != MPORT_OK) {
				warnx("%s", mport_err_string());
				resultCode = mport_err_code();
			} else {
				resultCode = configSet(mport, argv[2], argv[3]);
			}
		}
	} else if (!strcmp(cmd, "mirror")) {
		if (argc < 2) {
			mport_instance_free(mport);
			usage();
		}
		if (!strcmp(argv[1], "list")) {
			loadIndex(mport);
			printf("To set a mirror, use the following command:\n");
			printf("mport set config mirror_region <country>\n\n");
			resultCode = mport_index_print_mirror_list(mport);
		} else if (!strcmp(argv[1], "select")) {
			if (mport_require_writable(mport) != MPORT_OK) {
				warnx("%s", mport_err_string());
				resultCode = mport_err_code();
			} else {
				loadIndex(mport);
				resultCode = mport_index_select_fastest_mirror(mport);
				if (resultCode != MPORT_OK)
					warnx("%s", mport_err_string());
			}
		}
	} else if (!strcmp(cmd, "cpe")) {
		if (argc == 1) {
			resultCode = cpeList(mport);
		} else {
			for (i = 1; i < argc; i++) {
				tempResultCode = cpeGet(mport, argv[i]);
				if (tempResultCode != 0)
					resultCode = tempResultCode;
			}
		}
	} else if (!strcmp(cmd, "purl")) {
		if (argc == 1) {
			resultCode = purlList(mport);
		} else {
			for (i = 1; i < argc; i++) {
				tempResultCode = purlGet(mport, argv[i]);
				if (tempResultCode != 0)
					resultCode = tempResultCode;
			}
		}
	} else if (!strcmp(cmd, "deleteall")) {
		resultCode = deleteAll(mport);
	} else if (!strcmp(cmd, "autoremove")) {
		resultCode = mport_autoremove(mport);
	} else if (!strcmp(cmd, "verify")) {
		int local_argc = argc;
		char *const *local_argv = argv;
		int rflag = 0;
		int dflag = 0;

		if (local_argc > 1) {
			int ch2;
			reset_getopt();
			while ((ch2 = getopt(local_argc, local_argv, "dr")) != -1) {
				switch (ch2) {
				case 'd':
					dflag = 1;
					break;
				case 'r':
					rflag = 1;
					break;
				}
			}
			local_argc -= optind;
			local_argv += optind;
		}

		if (dflag) {
			int nmissing = mport_check_missing_depends(mport);
			if (nmissing < 0) {
				warnx("%s", mport_err_string());
				resultCode = mport_err_code();
			} else if (nmissing == 0) {
				printf("All dependencies are satisfied.\n");
			} else {
				printf("%d missing dependenc%s found.\n", nmissing,
				    nmissing == 1 ? "y" : "ies");
				resultCode = MPORT_ERR_WARN;
			}

			int nlibs = mport_check_missing_shlibs(mport);
			if (nlibs < 0) {
				warnx("%s", mport_err_string());
				resultCode = mport_err_code();
			} else if (nlibs == 0) {
				printf("All required shared libraries are provided.\n");
			} else {
				printf("%d missing shared librar%s found.\n", nlibs,
				    nlibs == 1 ? "y" : "ies");
				resultCode = MPORT_ERR_WARN;
			}
		}

		if (rflag && mport_require_writable(mport) != MPORT_OK) {
			warnx("%s", mport_err_string());
			resultCode = mport_err_code();
		} else if (rflag) {
			for (i = 0; i < local_argc; i++) {
				mportPackageMeta **packs = lookup_package(mport, local_argv[i]);
				if (packs == NULL) {
					continue;
				}
				tempResultCode = mport_recompute_checksums(mport, *packs);
				if (tempResultCode != 0)
					resultCode = tempResultCode;
				mport_pkgmeta_vec_free(packs);
			}
		}

		if (!dflag && !rflag) {
			if (argc > 1) {
				resultCode = verify_many(mport, argc, argv, true);
			} else {
				resultCode = verify(mport);
			}
		}
	} else if (!strcmp(cmd, "version")) {
		int local_argc = argc;
		char *const *local_argv = argv;
		const char *portsdir = NULL;
		const char *env_portsdir;
		int ch2, tflag = 0, Iflag = 0;
		char limit = '\0', exclude = '\0';

		reset_getopt();
		while ((ch2 = getopt(local_argc, local_argv, "IL:l:P:t")) != -1) {
			switch (ch2) {
			case 'I':
				Iflag = 1;
				break;
			case 'L':
			case 'l':
				if (strlen(optarg) != 1 || strchr("<=>?!", optarg[0]) == NULL) {
					warnx("Invalid status character '%s'", optarg);
					mport_instance_free(mport);
					usage();
				}
				if (ch2 == 'l')
					limit = optarg[0];
				else
					exclude = optarg[0];
				break;
			case 'P':
				portsdir = optarg;
				break;
			case 't':
				tflag = 1;
				break;
			default:
				mport_instance_free(mport);
				usage();
			}
		}
		local_argc -= optind;
		local_argv += optind;

		if (tflag) {
			if (local_argv[0] == NULL) {
				fprintf(stderr, "Usage: mport version -t <v1> <v2>\n");
				return -2;
			}
			if (local_argv[1] == NULL) {
				fprintf(stderr, "Usage: mport version -t <v1> <v2>\n");
				return -2;
			}
			resultCode = mport_version_cmp(local_argv[0], local_argv[1]);
			printf("%c\n", resultCode == 0 ? '=' : resultCode == -1 ? '<' : '>');
		} else {
			if (Iflag && portsdir != NULL) {
				warnx("-I and -P are mutually exclusive");
				mport_instance_free(mport);
				usage();
			}
			if (!Iflag && portsdir == NULL) {
				env_portsdir = getenv("PORTSDIR");
				if (env_portsdir != NULL && env_portsdir[0] != '\0')
					portsdir = env_portsdir;
			}
			if (portsdir != NULL && portsdir[0] == '\0') {
				warnx("Empty ports directory");
				mport_instance_free(mport);
				usage();
			}
			resultCode =
			    version_list(mport, portsdir, limit, exclude, local_argc, local_argv);
		}
	} else if (!strcmp(cmd, "which")) {
		int local_argc = argc;
		char *const *local_argv = argv;
		if (local_argc > 1) {
			int ch2, oflag;
			oflag = 0;
			reset_getopt();
			while ((ch2 = getopt(local_argc, local_argv, "qo")) != -1) {
				switch (ch2) {
				case 'q':
					mport->verbosity = MPORT_VQUIET;
					break;
				case 'o':
					oflag = 1;
					break;
				}
			}
			local_argc -= optind;
			local_argv += optind;
			resultCode = which(mport, *local_argv, oflag);
		} else {
			usage();
		}
	} else {
		mport_instance_free(mport);
		usage();
	}

	/* per-transaction triggers for everything this run installed or removed */
	if (!system_command && mport_triggers_execute(mport) != MPORT_OK) {
		warnx("%s", mport_err_string());
		if (resultCode == MPORT_OK)
			resultCode = mport_err_code();
	}

	mport_instance_free(mport);
	if (registry_lock != -1)
		close(registry_lock);
	exit(resultCode);
}

static int
system_upgrade_command(mportInstance *mport, int argc, char *const *argv)
{
	static const struct option options[] = { { "bootstrap", no_argument, NULL, 'B' },
		{ "dry-run", no_argument, NULL, 'n' }, { "resolve", required_argument, NULL, 'r' },
		{ NULL, 0, NULL, 0 } };
	const char *resolve = NULL;
	bool dry_run = false, bootstrap = false;
	int opt;

	reset_getopt();
	while ((opt = getopt_long(argc, argv, "+n", options, NULL)) != -1) {
		switch (opt) {
		case 'n':
			dry_run = true;
			break;
		case 'B':
			bootstrap = true;
			break;
		case 'r':
			resolve = optarg;
			break;
		default:
			RETURN_ERROR(MPORT_ERR_FATAL, "Invalid system-upgrade option");
		}
	}
	if (resolve != NULL && argc == optind && !dry_run && !bootstrap) {
		if (mport_require_writable(mport) != MPORT_OK)
			RETURN_CURRENT_ERROR;
		int fd = open(MPORT_INST_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (fd == -1)
			RETURN_ERROR(MPORT_ERR_FATAL, "Cannot open package registry");
		int ret = flock(fd, LOCK_EX | LOCK_NB) == 0 ?
		    mport_config_resolve(mport, resolve) :
		    SET_ERROR(MPORT_ERR_FATAL, "Cannot lock package registry");
		close(fd);
		return ret;
	}
	if (resolve != NULL || argc - optind != 3)
		RETURN_ERROR(MPORT_ERR_FATAL,
		    "Usage: system-upgrade [-n] [--bootstrap] catalog signature key");
	if (!dry_run && mport_require_writable(mport) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	return mport_system_upgrade(
	    mport, argv[optind], argv[optind + 1], argv[optind + 2], dry_run, bootstrap);
}

static void
reset_getopt(void)
{
#if defined(__MidnightBSD__)
	optreset = 1;
#endif
	optind = 1;
}

static void
usage(void)
{
	show_version(NULL, 2);

	fprintf(stderr,
	    "usage: mport [-c chroot dir] [-o output] [-b|q|V] [-fUV] <command> [args...]\n\n"
	    "Global options:\n"
	    "  -c <dir>    Set chroot directory\n"
	    "  -o <file>   Set output file\n"
	    "  -f          Force operation\n"
	    "  -h          Show help\n"
	    "  -q          Quiet mode\n"
	    "  -b          Brief output\n\n"
	    "  -V          Verbose mode\n"
	    "  -U          No index update\n"
	    "  --allow-old-release\n"
	    "              Install package files built for another OS release\n"
	    "  -v          Show version\n"
	    "Commands:\n"
	    "  Package Management:\n"
	    "    add [-Al] <package file>    Install package from file\n"
	    "    install [-AMry] <package>     Install package from repository\n"
	    "    delete <package>            Remove installed package\n"
	    "    update [package]            Update installed package(s)\n"
	    "    upgrade                     Upgrade all outdated packages\n"
	    "    system-upgrade [-n] [--bootstrap] catalog signature key\n"
	    "    system-upgrade --boot-environment name catalog signature key\n"
	    "    system-upgrade --ufs-kernel catalog signature key\n"
	    "    system-upgrade --ufs-world\n"
	    "    system-upgrade --ufs-resolve path\n"
	    "    system-upgrade --resolve path\n"
	    "    autoremove                  Remove automatically installed packages\n"
	    "    clean                       Clean package cache\n"
	    "    verify [-d] [-r] [package]       Verify installed packages\n"
	    "      -d                            Check for missing dependencies and shared libraries\n"
	    "    deleteall                   Remove all installed packages\n\n"
	    "  Information:\n"
	    "    catalog                     List available applications as TSV\n"
	    "    search <query>              Search for packages\n"
	    "    query [-aCgix] [-e expr] <format> [pattern ...]\n"
	    "    info [-bBe] <package>       Display package information\n"
	    "    list [-t app|system] [updates|prime]\n"
	    "                                List installed packages\n"
	    "    which [-qo] <file>          Find which package provides a file\n"
	    "    shlib [-q] [-P|-R] <library>  Show which packages provide or require a library\n"
	    "    stats                       Show package statistics\n\n"
	    "  Index and Repository:\n"
	    "    index                       Update package index\n"
	    "    mirror list                 List available mirrors\n"
	    "    mirror select               Select fastest mirror\n"
	    "    download [-ad] <package>    Download package without installing\n\n"
	    "  Configuration:\n"
	    "    config list                 List all settings\n"
	    "    config get <setting>        Get value of a setting\n"
	    "    config set <setting> <val>  Set value of a setting\n\n"
	    "  Security:\n"
	    "    audit [package]             Check for security vulnerabilities\n"
	    "    lock <package>              Lock package against modifications\n"
	    "    unlock <package>            Unlock package\n"
	    "    locks                       List locked packages\n"
	    "    cpe [package]               List Common Platform Enumeration info\n"
	    "    purl [package]              List Package URL info\n"
	    "  Miscellaneous:\n"
	    "    annotate [-aqADS]           Manage annotations\n"
	    "    import <file>               Import package list\n"
	    "    export <file>               Export package list\n"
	    "    shell                       Open SQLite shell for package database\n"
	    "    version [-I|-P <dir>] [-l <c>] [-L <c>] [pkg ...]\n"
	    "                                Compare installed packages with the index or ports\n"
	    "    version -t <v1> <v2>        Compare two version strings\n");
	exit(EXIT_FAILURE);
}

static void
show_version(/*@null@*/ mportInstance *mport, int count)
{
	char *version = NULL;
	if (count == 1)
		version = mport_version_short(mport);
	else
		version = mport_version(mport);
	fprintf(stderr, "%s", version != NULL ? version : "");
	if (mport == NULL)
		fprintf(stderr, "(Host OS version, not configured)\n\n");
	free(version);
}

static int
loadIndex(/*@notnull@*/ mportInstance *mport)
{
	int result = mport_index_load(mport);
	if (result == MPORT_ERR_WARN)
		warnx("%s", mport_err_string());
	else if (result != MPORT_OK)
		errx(4, "Unable to load index %s", mport_err_string());
	return result;
}

/*
 * Compare installed packages with the index, or with the ports tree at
 * portsdir when it is set, printing one status character per package in the
 * form "version -t" uses, plus "?" when there is nothing to compare with and
 * "!" when the comparison failed.
 */
static int
version_list(/*@notnull@*/ mportInstance *mport, /*@null@*/ const char *portsdir, char limit,
    char exclude, int argc, /*@notnull@*/ char *const *argv)
{
	mportPackageMeta **packs = NULL;
	mportPackageMeta **p;
	int resultCode = MPORT_OK;
	int tempResultCode;
	int i;

	/* A ports tree comparison must work on an offline build host. */
	if (portsdir == NULL)
		loadIndex(mport);

	if (argc == 0) {
		if (mport_pkgmeta_list(mport, &packs) != MPORT_OK) {
			warnx("%s", mport_err_string());
			mport_pkgmeta_vec_free(packs);
			return (MPORT_ERR_FATAL);
		}
		for (p = packs; p != NULL && *p != NULL; p++) {
			tempResultCode = version_print(mport, portsdir, *p, limit, exclude);
			if (tempResultCode != MPORT_OK)
				resultCode = tempResultCode;
		}
		mport_pkgmeta_vec_free(packs);
		return (resultCode);
	}

	for (i = 0; i < argc; i++) {
		packs = lookup_package(mport, argv[i]);
		if (packs == NULL) {
			resultCode = MPORT_ERR_WARN;
			continue;
		}
		for (p = packs; *p != NULL; p++) {
			tempResultCode = version_print(mport, portsdir, *p, limit, exclude);
			if (tempResultCode != MPORT_OK)
				resultCode = tempResultCode;
		}
		mport_pkgmeta_vec_free(packs);
	}

	return (resultCode);
}

static int
version_print(/*@notnull@*/ mportInstance *mport, /*@null@*/ const char *portsdir,
    /*@notnull@*/ mportPackageMeta *pack, char limit, char exclude)
{
	char *pkgname = NULL;
	char *remote = NULL;
	char *namever = NULL;
	char *detail = NULL;
	const char *source = portsdir != NULL ? "port" : "index";
	char status;
	int cmp;
	int ret;

	if (portsdir != NULL)
		ret = mport_ports_version_get(mport, portsdir, pack, &remote);
	else
		ret = mport_index_version_get(mport, pack, &pkgname, &remote);

	if (ret != MPORT_OK) {
		status = '!';
		ret = asprintf(&detail, "%s", mport_err_string());
	} else if (remote == NULL) {
		status = '?';
		ret = asprintf(&detail, "not in the %s", portsdir != NULL ? "ports tree" : "index");
	} else if (pkgname != NULL && strcmp(pkgname, pack->name) != 0) {
		/* only the origin matched: the index carries a replacement */
		status = '<';
		ret = asprintf(&detail, "index has %s-%s", pkgname, remote);
	} else {
		cmp = mport_version_cmp(pack->version, remote);
		status = cmp < 0 ? '<' : cmp > 0 ? '>' : '=';
		ret = asprintf(&detail, "%s has %s", source, remote);
	}
	free(pkgname);
	free(remote);

	if (ret == -1 || asprintf(&namever, "%s-%s", pack->name, pack->version) == -1) {
		free(detail);
		warnx("Out of memory.");
		return (MPORT_ERR_FATAL);
	}

	if ((limit == '\0' || status == limit) && (exclude == '\0' || status != exclude)) {
		if (mport->verbosity == MPORT_VQUIET)
			printf("%s\n", namever);
		else if (mport->verbosity == MPORT_VVERBOSE)
			printf("%-40s %c   %s\n", namever, status, detail);
		else
			printf("%-40s %c\n", namever, status);
	}

	free(namever);
	free(detail);
	return (status == '!' ? MPORT_ERR_WARN : MPORT_OK);
}

static mportIndexEntry **
lookupIndex(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName)
{
	mportIndexEntry **indexEntries = NULL;

	if (mport_index_lookup_pkgname(mport, packageName, &indexEntries) != MPORT_OK) {
		fprintf(stderr, "Error looking up package name %s: %d %s\n", packageName,
		    mport_err_code(), mport_err_string());
		errx(mport_err_code(), "%s", mport_err_string());
	}

	return (indexEntries);
}

static int
search(/*@notnull@*/ mportInstance *mport, /*@null@*/ char **query)
{
	mportIndexEntry **indexEntry = NULL;

	if (query == NULL || *query == NULL) {
		fprintf(stderr, "Search terms required\n");
		return (1);
	}

	while (query != NULL && *query != NULL) {
		/*
		 * On failure mport_index_search_term() may leave a partially
		 * built vector (a non-NULL entry with NULL fields), so only
		 * print when it succeeds -- but still free whatever it
		 * allocated.
		 */
		if (mport_index_search_term(mport, &indexEntry, *query) == MPORT_OK &&
		    indexEntry != NULL) {
			for (mportIndexEntry **e = indexEntry; *e != NULL; e++) {
				fprintf(stdout, "%s\t%s\t%s\n", (*e)->pkgname, (*e)->version,
				    (*e)->comment);
			}
		}
		if (indexEntry != NULL) {
			mport_index_entry_free_vec(indexEntry);
			indexEntry = NULL;
		}
		query++;
	}

	return (0);
}

static int
query(/*@notnull@*/ mportInstance *mport, int argc, /*@notnull@*/ char *argv[])
{
	mportQueryOptions opts;
	mportPackageMeta **packs = NULL;
	const char *format;
	int ch2;
	int result;

	memset(&opts, 0, sizeof(opts));
	opts.case_sensitive = false;
	opts.match = MPORT_QUERY_MATCH_EXACT;

	reset_getopt();
	while ((ch2 = getopt(argc, argv, "aCe:F:gix")) != -1) {
		switch (ch2) {
		case 'a':
			opts.all = true;
			break;
		case 'C':
			opts.case_sensitive = true;
			break;
		case 'e':
			opts.expression = optarg;
			break;
		case 'F':
			warnx("mport query -F is not supported yet");
			return MPORT_ERR_WARN;
		case 'g':
			opts.match = MPORT_QUERY_MATCH_GLOB;
			break;
		case 'i':
			opts.case_sensitive = false;
			break;
		case 'x':
			opts.match = MPORT_QUERY_MATCH_REGEX;
			break;
		default:
			fprintf(stderr,
			    "Usage: mport query [-aCgix] [-e expression] <format> [pattern ...]\n");
			return MPORT_ERR_WARN;
		}
	}

	if (optind >= argc) {
		fprintf(
		    stderr, "Usage: mport query [-aCgix] [-e expression] <format> [pattern ...]\n");
		return MPORT_ERR_WARN;
	}

	format = argv[optind++];
	opts.patterns = &argv[optind];
	opts.pattern_count = argc - optind;
	if (opts.pattern_count == 0)
		opts.all = true;

	result = mport_query_installed(mport, &opts, &packs);
	if (result != MPORT_OK) {
		warnx("%s", mport_err_string());
		return result;
	}

	if (packs == NULL)
		return MPORT_OK;

	result = mport_query_print(mport, packs, format, stdout);
	if (result != MPORT_OK)
		warnx("%s", mport_err_string());

	mport_pkgmeta_vec_free(packs);
	return result;
}

static int
lock(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName)
{
	mportPackageMeta **packs = lookup_package(mport, packageName);

	if (packs != NULL) {
		mport_lock_lock(mport, (*packs));
		mport_pkgmeta_vec_free(packs);
		return (MPORT_OK);
	}

	return (MPORT_ERR_FATAL);
}

static int
unlock(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName)
{
	mportPackageMeta **packs = lookup_package(mport, packageName);

	if (packs != NULL) {
		mport_lock_unlock(mport, (*packs));
		mport_pkgmeta_vec_free(packs);
		return (MPORT_OK);
	}

	return (MPORT_ERR_FATAL);
}

static int
stats(/*@notnull@*/ mportInstance *mport)
{
	char flatsize_str[8];
	mportStats *s = NULL;
	if (mport_stats(mport, &s) != MPORT_OK) {
		warnx("%s", mport_err_string());
		return (1);
	}

	humanize_number(flatsize_str, sizeof(flatsize_str), s->pkg_installed_size, "B",
	    HN_AUTOSCALE, HN_DECIMAL | HN_IEC_PREFIXES);

	printf("Local package database:\n");
	printf("\tInstalled packages: %u\n", s->pkg_installed);
	printf("\tDisk space occupied: %s\n", flatsize_str);
	printf("\nRemote package database:\n");
	printf("\tPackages available: %u\n", s->pkg_available);

	free(s);

	return (0);
}
/*@end@*/

static int
info(/*@notnull@*/ mportInstance *mport, /*@null@*/ const char *packageName)
{
	if (packageName == NULL) {
		warnx("%s", "Specify package name");
		return (1);
	}

	char *out = mport_info(mport, packageName);
	if (out == NULL) {
		warnx("%s", mport_err_string());
		return (1);
	}

	printf("%s", out);
	free(out);

	return (0);
}

/* mport info -b / -B: the registered shared library lists of a package */
static int
info_shlibs(
    /*@notnull@*/ mportInstance *mport, /*@null@*/ const char *packageName, int provided,
    int required)
{
	mportPackageMeta **packs = NULL;
	stringlist_t prov = tll_init();
	stringlist_t req = tll_init();

	if (packageName == NULL) {
		warnx("%s", "Specify package name");
		return (1);
	}

	if (mport_pkgmeta_search_master(mport, &packs, "pkg=%Q", packageName) != MPORT_OK) {
		warnx("%s", mport_err_string());
		return (1);
	}
	if (packs == NULL || packs[0] == NULL) {
		warnx("%s is not installed", packageName);
		mport_pkgmeta_vec_free(packs);
		return (1);
	}

	if (mport_shlibs_get(mport, packs[0]->name, provided ? &prov : NULL,
		required ? &req : NULL) != MPORT_OK) {
		warnx("%s", mport_err_string());
		mport_pkgmeta_vec_free(packs);
		return (1);
	}

	mport_drop_privileges();

	if (mport->verbosity != MPORT_VQUIET)
		printf("%s-%s:\n", packs[0]->name, packs[0]->version);
	if (provided) {
		if (mport->verbosity != MPORT_VQUIET)
			printf("Provided shared libraries:\n");
		tll_foreach(prov, it)
		    printf("%s%s\n", mport->verbosity != MPORT_VQUIET ? "\t" : "", it->item);
	}
	if (required) {
		if (mport->verbosity != MPORT_VQUIET)
			printf("Required shared libraries:\n");
		tll_foreach(req, it)
		    printf("%s%s\n", mport->verbosity != MPORT_VQUIET ? "\t" : "", it->item);
	}

	tll_free_and_free(prov, free);
	tll_free_and_free(req, free);
	mport_pkgmeta_vec_free(packs);

	return (0);
}

/* mport shlib: who provides or requires a library */
static int
shlib(/*@notnull@*/ mportInstance *mport, /*@null@*/ const char *library, bool providers,
    bool requirers)
{
	mportPackageMeta **packs = NULL;
	int ret = 0;

	if (library == NULL) {
		warnx("%s", "Specify a library name");
		return (1);
	}

	mport_drop_privileges();

	if (providers) {
		if (mport_shlib_providers(mport, library, &packs) != MPORT_OK) {
			warnx("%s", mport_err_string());
			return (1);
		}
		if (mport->verbosity != MPORT_VQUIET)
			printf("%s is provided by:\n", library);
		for (int i = 0; packs != NULL && packs[i] != NULL; i++)
			printf("%s%s-%s\n", mport->verbosity != MPORT_VQUIET ? "\t" : "",
			    packs[i]->name, packs[i]->version);
		if (packs == NULL && mport->verbosity != MPORT_VQUIET)
			printf("\t%s\n",
			    mport_shlib_in_base(library) ? "the base system" :
							   "no installed package");
		mport_pkgmeta_vec_free(packs);
		packs = NULL;
	}

	if (requirers) {
		if (mport_shlib_requirers(mport, library, &packs) != MPORT_OK) {
			warnx("%s", mport_err_string());
			return (1);
		}
		if (mport->verbosity != MPORT_VQUIET)
			printf("%s is required by:\n", library);
		for (int i = 0; packs != NULL && packs[i] != NULL; i++)
			printf("%s%s-%s\n", mport->verbosity != MPORT_VQUIET ? "\t" : "",
			    packs[i]->name, packs[i]->version);
		if (packs == NULL && mport->verbosity != MPORT_VQUIET)
			printf("\tno installed package\n");
		mport_pkgmeta_vec_free(packs);
		packs = NULL;
	}

	return (ret);
}

static int
which(/*@notnull@*/ mportInstance *mport, /*@null@*/ const char *filePath, bool origin)
{
	/*@null@*/ /*@only@*/ mportPackageMeta *pack = NULL;
	int rc = 0;

	if (filePath == NULL) {
		warnx("%s", "Specify file path");
		return (1);
	}

	if (mport_asset_get_package_from_file_path(mport, filePath, &pack) != MPORT_OK) {
		warnx("%s", mport_err_string());
		return (1);
	}

	mport_drop_privileges();

	if (pack != NULL && pack->origin != NULL) {
		if (mport->verbosity == MPORT_VQUIET && origin) {
			printf("%s\n", pack->origin);
		} else if (mport->verbosity == MPORT_VQUIET) {
			printf("%s-%s\n", pack->name, pack->version);
		} else if (origin) {
			printf("%s was installed by package %s\n", filePath, pack->origin);
		} else {
			printf("%s was installed by package %s-%s\n", filePath, pack->name,
			    pack->version);
		}
	} else {
		/* no installed package owns it; fail so scripts can tell, as pkg-which(8) */
		if (mport->verbosity != MPORT_VQUIET)
			printf("%s was not found in the database\n", filePath);
		rc = 1;
	}

	mport_pkgmeta_free(pack);

	return (rc);
}

static int
add(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *filename,
    mportAutomatic automatic)
{
	struct stat sb;
	int resultCode;

	/* Report bad package files here; the bundle open path below fails
	   without emitting a message of its own. */
	if (stat(filename, &sb) != 0) {
		warn("%s", filename);
		return (MPORT_ERR_FATAL);
	}

	if (!S_ISREG(sb.st_mode)) {
		warnx("%s: not a regular file", filename);
		return (MPORT_ERR_FATAL);
	}

	resultCode = mport_install_primative(mport, filename, NULL, automatic);
	if (resultCode != MPORT_OK)
		warnx("%s", mport_err_string());

	return (resultCode);
}

static bool
ports_tree_populated(/*@notnull@*/ const char *portsDir)
{
	DIR *dir;
	struct dirent *entry;
	struct stat sb;
	char path[FILENAME_MAX];

	if (stat(portsDir, &sb) != 0 || !S_ISDIR(sb.st_mode))
		return false;

	dir = opendir(portsDir);
	if (dir == NULL)
		return false;

	while ((entry = readdir(dir)) != NULL) {
		if (entry->d_name[0] == '.')
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", portsDir, entry->d_name) >=
		    (int)sizeof(path))
			continue;
		if (stat(path, &sb) == 0 && S_ISDIR(sb.st_mode)) {
			closedir(dir);
			return true;
		}
	}

	closedir(dir);
	return false;
}

static bool
find_port_origin(/*@notnull@*/ const char *portsDir, /*@notnull@*/ const char *portName,
    /*@out@*/ char *origin, size_t originSize)
{
	DIR *dir;
	struct dirent *entry;
	struct stat sb;
	char path[FILENAME_MAX];

	if (originSize == 0)
		return false;

	dir = opendir(portsDir);
	if (dir == NULL)
		return false;

	while ((entry = readdir(dir)) != NULL) {
		if (entry->d_name[0] == '.')
			continue;
		if (snprintf(path, sizeof(path), "%s/%s/%s/Makefile", portsDir, entry->d_name,
			portName) >= (int)sizeof(path))
			continue;
		if (stat(path, &sb) == 0 && S_ISREG(sb.st_mode)) {
			if (snprintf(origin, originSize, "%s/%s", entry->d_name, portName) >=
			    (int)originSize) {
				closedir(dir);
				return false;
			}
			closedir(dir);
			return true;
		}
	}

	closedir(dir);
	return false;
}

static void
print_ports_install_hint(/*@notnull@*/ const char *packageName)
{
	const char *portsDir = "/usr/mports";
	char origin[FILENAME_MAX];
	char stripped[FILENAME_MAX];
	char *last_dash;
	const char *hintName = packageName;

	if (!ports_tree_populated(portsDir))
		return;

	if (!find_port_origin(portsDir, packageName, origin, sizeof(origin))) {
		if (strlcpy(stripped, packageName, sizeof(stripped)) >= sizeof(stripped))
			stripped[0] = '\0';
		last_dash = strrchr(stripped, '-');
		if (last_dash != NULL && last_dash != stripped) {
			*last_dash = '\0';
			if (find_port_origin(portsDir, stripped, origin, sizeof(origin)))
				hintName = stripped;
		}
	}

	if (hintName != packageName ||
	    find_port_origin(portsDir, packageName, origin, sizeof(origin))) {
		fprintf(stderr,
		    "The package '%s' is not available as a binary package, but a port exists "
		    "in %s.\n"
		    "You can install it manually by running:\n"
		    "  cd %s/%s\n"
		    "  make install clean\n",
		    packageName, portsDir, portsDir, origin);
		return;
	}

	fprintf(stderr,
	    "A ports tree exists in %s. To look for a matching port, run:\n"
	    "  cd %s\n"
	    "  make search name=%s\n",
	    portsDir, portsDir, packageName);
}

static int
install(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName,
    mportAutomatic automatic)
{
	mportIndexEntry **indexEntry = NULL;
	mportIndexEntry **ie = NULL;
	mportIndexEntry **i2 = NULL;
	int resultCode = MPORT_OK;
	int item;
	int choice;
	int i;

	indexEntry = lookupIndex(mport, packageName);
	if (indexEntry == NULL || *indexEntry == NULL) {
		int loc = -1;
		size_t len = strlen(packageName);
		for (i = (int)len - 1; i >= 0; i--) {
			if (packageName[i] == '-') {
				loc = i;
				break;
			}
		}

		if (loc > 0) {
			char *d = strdup(packageName);
			if (d == NULL) {
				fprintf(stderr, "strdup failed\n");
				exit(EXIT_FAILURE);
			}
			const char *v = &d[loc + 1];
			d[loc] = '\0'; /* hack off the version number */
			mport_index_entry_free_vec(
			    indexEntry); /* free the empty result from the full-name lookup */
			indexEntry = lookupIndex(mport, d);
			if (indexEntry == NULL || (*indexEntry) == NULL ||
			    strcmp(v, (*indexEntry)->version) != 0) {
				fprintf(
				    stderr, "Package %s not found in the index.\n", packageName);
				print_ports_install_hint(packageName);
				if (indexEntry != NULL)
					mport_index_entry_free_vec(indexEntry);
				free(d);
				exit(4);
			}
			free(d);
		}
	}

	if (indexEntry == NULL || *indexEntry == NULL) {
		fprintf(stderr, "Package %s not found in the index.\n", packageName);
		print_ports_install_hint(packageName);
		exit(4);
	}

	ie = indexEntry;
	if (indexEntry[1] != NULL) {
		printf("Multiple packages found. Please select one:\n");
		i2 = indexEntry;
		item = 0;
		while (*i2 != NULL) {
			printf("%d. %s-%s\n", item, (*i2)->pkgname, (*i2)->version);
			item++;
			i2++;
		}
		int scan_result;
		while ((scan_result = scanf("%d", &choice)) < 1 || choice >= item || choice < 0) {
			if (scan_result == EOF) {
				fprintf(stderr, "\nNo selection made.\n");
				mport_index_entry_free_vec(ie);
				exit(4);
			}
			/* scanf left the offending input in the buffer; discard the
			   rest of the line so we don't spin forever. */
			int ch;
			while ((ch = getchar()) != '\n' && ch != EOF)
				;
			fprintf(stderr, "Please select an entry 0 - %d\n", item - 1);
		}
		item = 0;
		while (*indexEntry != NULL) {
			if (item == choice)
				break;
			item++;
			indexEntry++;
		}
	}

	if (indexEntry != NULL && *indexEntry != NULL) {
		resultCode = mport_install(
		    mport, (*indexEntry)->pkgname, (*indexEntry)->version, NULL, automatic);
	}

	mport_index_entry_free_vec(ie);

	return (resultCode);
}

/*
 * Inner recursive worker for reinstall_dependents.
 * visited/visit_count/visit_max guard against reinstalling the same package
 * twice when it appears as a dependent via multiple paths in the tree.
 * The visited array grows dynamically; visit_count and visit_cap are updated
 * in place so callers can free every entry on return.
 */
static int
reinstall_dependents_impl(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *baseName,
    /*@notnull@*/ /*@out@*/ char ***visited_p, /*@notnull@*/ /*@out@*/ size_t *visit_count,
    /*@notnull@*/ /*@out@*/ size_t *visit_cap)
{
	mportPackageMeta **packs = NULL;
	mportPackageMeta **updepends = NULL;
	mportPackageMeta **dep;
	size_t v;
	int resultCode = MPORT_OK;

	if (mport_pkgmeta_search_master(mport, &packs, "LOWER(pkg)=LOWER(%Q)", baseName) !=
		MPORT_OK ||
	    packs == NULL || packs[0] == NULL) {
		mport_pkgmeta_vec_free(packs);
		return MPORT_OK;
	}

	if (mport_pkgmeta_get_updepends(mport, packs[0], &updepends) != MPORT_OK) {
		mport_pkgmeta_vec_free(packs);
		warnx("%s", mport_err_string());
		return MPORT_ERR_FATAL;
	}
	mport_pkgmeta_vec_free(packs);

	if (updepends == NULL)
		return MPORT_OK;

	for (dep = updepends; *dep != NULL; dep++) {
		bool already_visited = false;
		for (v = 0; v < *visit_count; v++) {
			if (strcmp((*visited_p)[v], (*dep)->name) == 0) {
				already_visited = true;
				break;
			}
		}
		if (already_visited)
			continue;

		/* grow visited array if needed */
		if (*visit_count >= *visit_cap) {
			size_t new_cap = *visit_cap * 2;
			char **grown = reallocarray(*visited_p, new_cap, sizeof(char *));
			if (grown == NULL) {
				warnx("reinstall_dependents: out of memory growing visited set");
				resultCode = MPORT_ERR_FATAL;
				break;
			}
			*visited_p = grown;
			*visit_cap = new_cap;
		}

		char *n = strdup((*dep)->name);
		if (n != NULL)
			(*visited_p)[(*visit_count)++] = n;

		if (install(mport, (*dep)->name, (*dep)->automatic) == MPORT_OK) {
			if (reinstall_dependents_impl(
				mport, (*dep)->name, visited_p, visit_count, visit_cap) != MPORT_OK)
				resultCode = MPORT_ERR_FATAL;
		} else {
			resultCode = MPORT_ERR_FATAL;
		}
	}

	mport_pkgmeta_vec_free(updepends);
	return resultCode;
}

/*
 * Recursively reinstall all installed packages that depend on packageName.
 * Resolves versioned inputs (e.g. "openssl-3.1.0") to the base package name
 * via the index before walking the reverse-dependency tree.
 */
static int
reinstall_dependents(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName)
{
	mportIndexEntry **ie = NULL;
	const char *baseName = packageName;
	char *stripped = NULL;

	/* resolve actual pkgname from index to handle "name-version" inputs */
	if (mport_index_lookup_pkgname(mport, packageName, &ie) == MPORT_OK && ie != NULL &&
	    *ie != NULL) {
		baseName = (*ie)->pkgname;
	} else {
		mport_index_entry_free_vec(ie);
		ie = NULL;
		const char *dash = strrchr(packageName, '-');
		if (dash != NULL && dash != packageName) {
			stripped = strndup(packageName, (size_t)(dash - packageName));
			if (stripped != NULL &&
			    mport_index_lookup_pkgname(mport, stripped, &ie) == MPORT_OK &&
			    ie != NULL && *ie != NULL) {
				baseName = (*ie)->pkgname;
			}
		}
	}

	size_t visit_cap = 32;
	size_t visit_count = 0;
	size_t i;
	char **visited = calloc(visit_cap, sizeof(char *));
	int ret = MPORT_ERR_FATAL;

	if (visited != NULL)
		ret =
		    reinstall_dependents_impl(mport, baseName, &visited, &visit_count, &visit_cap);

	for (i = 0; i < visit_count; i++)
		free(visited[i]);
	free(visited);
	mport_index_entry_free_vec(ie);
	free(stripped);

	return ret;
}

static int
deleteMany(/*@notnull@*/ mportInstance *mport, int argc, /*@notnull@*/ char *argv[], bool skipFirst)
{
	mportPackageMeta **packs = NULL;
	mportPackageMeta **flat_packs = NULL;
	mportPackageMeta **packs_orig = NULL;
	mportPackageMeta **sorted_packs = NULL;
	mportPackageMeta *pack;
	mportPackageMeta ***results;
	int start = skipFirst ? 1 : 0;
	size_t count = (size_t)(argc - start);
	int package_count = 0;
	int missing = 0;
	int locked = 0;
	long long total_flatsize = 0;
	char flatsize_str[8];
	int resultCode = MPORT_OK;
	size_t i;
	int j;
	int flat_idx = 0;

	results = calloc(count, sizeof(mportPackageMeta **));
	if (results == NULL) {
		warnx("Out of memory");
		return MPORT_ERR_FATAL;
	}

	printf("Installed packages to be REMOVED:\n\n");

	for (i = 0; i < count; i++) {
		packs_orig = NULL;
		if (mport_pkgmeta_search_master(
			mport, &packs_orig, "LOWER(pkg)=LOWER(%Q)", argv[start + i]) != MPORT_OK) {
			warnx("%s", mport_err_string());
			missing++;
			continue;
		}

		if (packs_orig == NULL) {
			warnx("No packages installed matching '%s'", argv[start + i]);
			missing++;
			continue;
		}

		results[i] = packs_orig;
		packs = packs_orig;
		while (*packs != NULL) {
			printf("\t%s: %s", (*packs)->name, (*packs)->version);
			if ((*packs)->flavor != NULL) {
				printf(",%s", (*packs)->flavor);
			}
			printf("\n");

			if (mport_lock_islocked((*packs)) == MPORT_LOCKED) {
				locked++;
			}

			package_count++;
			total_flatsize += (*packs)->flatsize;
			packs++;
		}
		printf("\n");
	}

	if (package_count == 0 || locked > 0 || missing > 0) {
		printf("%zu packages requested for removal: %d locked, %d missing\n", count, locked,
		    missing);
	}

	if (package_count == 0) {
		for (i = 0; i < count; i++)
			if (results[i] != NULL)
				mport_pkgmeta_vec_free(results[i]);
		free(results);
		return (MPORT_ERR_WARN);
	}

	humanize_number(flatsize_str, sizeof(flatsize_str), total_flatsize, "B", HN_AUTOSCALE,
	    HN_DECIMAL | HN_IEC_PREFIXES);

	printf("Packages to be deleted: %d\n", package_count);
	printf("Total disk space to be freed: %s\n", flatsize_str);

	if ((mport->confirm_cb)(
		"Proceed with deinstalling packages?", "Delete", "Don't delete", 0) != MPORT_OK) {
		for (i = 0; i < count; i++)
			if (results[i] != NULL)
				mport_pkgmeta_vec_free(results[i]);
		free(results);
		return (MPORT_ERR_WARN);
	}

	flat_packs = calloc((size_t)package_count, sizeof(mportPackageMeta *));
	if (flat_packs == NULL) {
		warnx("Out of memory");
		resultCode = MPORT_ERR_FATAL;
		goto cleanup;
	}

	for (i = 0; i < count; i++) {
		if (results[i] == NULL)
			continue;
		packs = results[i];
		while (*packs != NULL) {
			if (flat_idx < package_count) {
				flat_packs[flat_idx++] = *packs;
			}
			packs++;
		}
	}

	if (flat_idx != package_count) {
		warnx("Warning: package count mismatch during deletion (%d != %d)", flat_idx,
		    package_count);
		package_count = flat_idx;
	}

	sorted_packs = mport_pkgmeta_sort_dependencies(mport, flat_packs, package_count, false);
	if (sorted_packs == NULL) {
		resultCode = MPORT_ERR_FATAL;
		free(flat_packs);
		goto cleanup;
	}

	for (j = 0; j < package_count; j++) {
		pack = sorted_packs[j];
		if (mport_lock_islocked(pack) == MPORT_LOCKED) {
			warnx("Package '%s' is locked. skipping", pack->name);
			continue;
		}

		pack->action = MPORT_ACTION_DELETE;
		if (mport_delete_primative(mport, pack, mport->force) != MPORT_OK) {
			warnx("%s", mport_err_string());
			resultCode = MPORT_ERR_FATAL;
		}
	}

	free(flat_packs);
	free(sorted_packs);

cleanup:
	for (i = 0; i < count; i++) {
		if (results[i] != NULL)
			mport_pkgmeta_vec_free(results[i]);
	}

	free(results);
	return (resultCode);
}

static mportPackageMeta **
lookup_package(/*@notnull@*/ mportInstance *mport, /*@null@*/ const char *packageName)
{
	mportPackageMeta **packs = NULL;

	if (packageName == NULL) {
		warnx("%s", "Specify package name");
		return (NULL);
	}

	if (mport_pkgmeta_search_master(mport, &packs, "LOWER(pkg)=LOWER(%Q)", packageName) !=
	    MPORT_OK) {
		warnx("%s", mport_err_string());
		mport_pkgmeta_vec_free(packs);
		return NULL;
	}

	if (packs == NULL) {
		warnx("No packages installed matching '%s'", packageName);
		return NULL;
	}

	return packs;
}

static int delete(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName)
{
	mportPackageMeta **packs = lookup_package(mport, packageName);
	if (packs == NULL) {
		return (MPORT_ERR_FATAL);
	}

	mportPackageMeta **packs_orig = packs;
	while (*packs != NULL) {
		(*packs)->action = MPORT_ACTION_DELETE;
		if (mport_delete_primative(mport, *packs, mport->force) != MPORT_OK) {
			warnx("%s", mport_err_string());
			mport_pkgmeta_vec_free(packs_orig);
			return (MPORT_ERR_FATAL);
		}
		packs++;
	}

	mport_pkgmeta_vec_free(packs_orig);

	return (MPORT_OK);
}

/*
 * Settings pkg also reports but that mport derives from ABI_FILE, target_os
 * and the host rather than storing: ABI and ALTABI.
 */
static const char *const derivedSettings[] = { "ABI", "ALTABI", NULL };

static bool
isDerivedSetting(/*@notnull@*/ const char *settingName)
{
	for (const char *const *name = derivedSettings; *name != NULL; name++) {
		if (strcmp(settingName, *name) == 0)
			return true;
	}
	return false;
}

/* The value of a derived setting, or NULL with the library error set. */
static char *
configDerived(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *settingName)
{
	if (strcmp(settingName, "ABI") == 0)
		return mport_get_abi(mport);
	if (strcmp(settingName, "ALTABI") == 0)
		return mport_get_altabi(mport);
	return NULL;
}

/*
 * The stored settings, then the derived ones.  A derived value that cannot
 * be computed (a stale ABI_FILE, say) is reported as a warning; the listing
 * itself still succeeds, as it always has.
 */
static int
configList(/*@notnull@*/ mportInstance *mport)
{
	char **result = mport_setting_list(mport);
	char **ptr = result;

	if (result != NULL) {
		int c = 0;
		while (*result != NULL) {
			printf("%s\n", *result);
			result++;
			c++;
		}
		for (int i = 0; i < c; i++)
			free(ptr[i]);
		free(ptr);
	}

	for (const char *const *name = derivedSettings; *name != NULL; name++) {
		char *val = configDerived(mport, *name);
		if (val == NULL) {
			warnx("%s: %s", *name, mport_err_string());
			continue;
		}
		printf("%s=%s\n", *name, val);
		free(val);
	}

	mport_drop_privileges();

	return (MPORT_OK);
}

static int
configGet(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *settingName)
{
	char *val = NULL;

	if (settingName == NULL) {
		warnx("%s", "Specify setting name");
		return (1);
	}

	/* derived values print bare, as pkg config does, for scripts */
	if (isDerivedSetting(settingName)) {
		val = configDerived(mport, settingName);
		mport_drop_privileges();
		if (val == NULL) {
			warnx("%s", mport_err_string());
			return (1);
		}
		printf("%s\n", val);
		free(val);
		return (0);
	}

	val = mport_setting_get(mport, settingName);

	mport_drop_privileges();

	if (val != NULL) {
		printf("Setting %s value is %s\n", settingName, val);
		free(val);
	} else {
		printf("Setting %s is undefined.\n", settingName);
	}

	return 0;
}

static int
configSet(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *settingName,
    /*@notnull@*/ const char *val)
{
	if (settingName == NULL || val == NULL) {
		warnx("%s", "Specify setting name and value");
		return (1);
	}

	if (isDerivedSetting(settingName)) {
		mport_drop_privileges();
		warnx("%s is derived from ABI_FILE, the target_os setting and the host; "
		      "it cannot be set",
		    settingName);
		return (1);
	}

	int result = mport_setting_set(mport, settingName, val);

	mport_drop_privileges();

	if (result != MPORT_OK) {
		warnx("%s", mport_err_string());
		return mport_err_code();
	}

	return 0;
}

static int
purlGet(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName)
{
	int purl_total = 0;

	mportPackageMeta **packs = lookup_package(mport, packageName);

	mport_drop_privileges();

	if (packs == NULL) {
		return (MPORT_ERR_FATAL);
	}

	mportPackageMeta **packs_orig = packs;
	while (*packs != NULL) {
		char *purl = mport_purl_uri(*packs);
		if (purl != NULL) {
			printf("%s\n", purl);
			free(purl);
		}

		purl_total++;
		packs++;
	}

	mport_pkgmeta_vec_free(packs_orig);

	if (purl_total == 0) {
		return (MPORT_ERR_WARN);
	}

	return (MPORT_OK);
}

static int
purlList(/*@notnull@*/ mportInstance *mport)
{
	mportPackageMeta **packs = NULL;
	mportPackageMeta **packs_orig = NULL;
	int purl_total = 0;

	if (mport_pkgmeta_list(mport, &packs_orig) != MPORT_OK) {
		warnx("%s", mport_err_string());
		return mport_err_code();
	}

	mport_drop_privileges();

	if (packs_orig == NULL) {
		warnx("No packages installed.");
		return (1);
	}

	packs = packs_orig;
	while (*packs != NULL) {
		char *purl = mport_purl_uri(*packs);
		if (purl != NULL) {
			printf("%s", purl);
			free(purl);
		}

		purl_total++;
		packs++;
	}
	mport_pkgmeta_vec_free(packs_orig);

	if (purl_total == 0) {
		errx(EX_SOFTWARE, "No packages contained PURL information.");
	}

	return (0);
}

static int
cpeGet(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName)
{
	int cpe_total = 0;

	mportPackageMeta **packs = lookup_package(mport, packageName);

	mport_drop_privileges();

	if (packs == NULL) {
		return (MPORT_ERR_WARN);
	}

	mportPackageMeta **packs_orig = packs;
	while (*packs != NULL) {
		if ((*packs)->cpe != NULL && (*packs)->cpe[0] != '\0') {
			printf("%s\n", (*packs)->cpe);
			cpe_total++;
		}
		packs++;
	}

	mport_pkgmeta_vec_free(packs_orig);

	if (cpe_total == 0) {
		return (MPORT_ERR_WARN);
	}

	return (MPORT_OK);
}

static int
cpeList(/*@notnull@*/ mportInstance *mport)
{
	mportPackageMeta **packs = NULL;
	mportPackageMeta **packs_orig = NULL;
	int cpe_total = 0;

	if (mport_pkgmeta_list(mport, &packs_orig) != MPORT_OK) {
		warnx("%s", mport_err_string());
		return mport_err_code();
	}

	mport_drop_privileges();

	if (packs_orig == NULL) {
		warnx("No packages installed.");
		return (1);
	}

	packs = packs_orig;
	while (*packs != NULL) {
		if ((*packs)->cpe != NULL && (*packs)->cpe[0] != '\0') {
			printf("%s\n", (*packs)->cpe);
			cpe_total++;
		}
		packs++;
	}
	mport_pkgmeta_vec_free(packs_orig);

	if (cpe_total == 0) {
		errx(EX_SOFTWARE, "No packages contained CPE information.");
	}

	return (0);
}

static int
verify_many(
    /*@notnull@*/ mportInstance *mport, int argc, /*@notnull@*/ char *argv[], bool skipfirst)
{
	int total = 0;
	int start = skipfirst ? 1 : 0;
	int i;

	if (argc < 2) {
		fprintf(stderr, "Usage: mport verify <package>\n");
		return (MPORT_ERR_WARN);
	}

	for (i = start; i < argc; i++) {
		mportPackageMeta **pkg_matches = lookup_package(mport, argv[i]);
		mportPackageMeta **pkg;

		if (pkg_matches == NULL) {
			continue;
		}

		for (pkg = pkg_matches; *pkg != NULL; pkg++) {
			mport_verify_package(mport, *pkg);
			total++;
		}

		mport_pkgmeta_vec_free(pkg_matches);
	}

	printf("Packages verified: %d\n", total);

	return (MPORT_OK);
}

static int
verify(/*@notnull@*/ mportInstance *mport)
{
	mportPackageMeta **packs = NULL;
	mportPackageMeta **pack;
	int total = 0;

	if (mport_pkgmeta_list(mport, &packs) != MPORT_OK) {
		warnx("%s", mport_err_string());
		return mport_err_code();
	}

	if (packs == NULL) {
		warnx("No packages installed.");
		return (MPORT_ERR_WARN);
	}

	for (pack = packs; *pack != NULL; pack++) {
		mport_verify_package(mport, *pack);
		total++;
	}

	mport_pkgmeta_vec_free(packs);
	printf("Packages verified: %d\n", total);

	return (MPORT_OK);
}

static int
deleteAll(/*@notnull@*/ mportInstance *mport)
{
	mportPackageMeta **packs = NULL;
	mportPackageMeta **depends = NULL;
	int total = 0;
	int errors = 0;
	int skip;
	mportPackageMeta **p;

	if (mport_pkgmeta_list(mport, &packs) != MPORT_OK) {
		warnx("%s", mport_err_string());
		return (1);
	}

	if (packs == NULL) {
		fprintf(stderr, "No packages installed.\n");
		return (1);
	}

	if ((mport->confirm_cb)("Proceed with removing all packages on the system?", "Delete",
		"Don't delete", 0) != MPORT_OK) {
		mport_pkgmeta_vec_free(packs);
		return (MPORT_ERR_WARN); // User chose not to proceed
	}

	while (1) {
		skip = 0;
		for (p = packs; *p != NULL; p++) {
			if (mport_pkgmeta_get_updepends(mport, *p, &depends) == MPORT_OK) {
				if (depends == NULL) {
					if (delete (mport, (*p)->name) != MPORT_OK) {
						fprintf(stderr, "Error deleting %s\n", (*p)->name);
						errors++;
					}
					total++;
				} else {
					skip++;
					mport_pkgmeta_vec_free(depends);
				}
			}
		}
		if (skip == 0)
			break;
		mport_pkgmeta_vec_free(packs);
		if (mport_pkgmeta_list(mport, &packs) != MPORT_OK) {
			warnx("%s", mport_err_string());
			return (1);
		}
	}

	mport_pkgmeta_vec_free(packs);

	printf("Packages deleted: %d\nErrors: %d\nTotal: %d\n", total - errors, errors, total);
	return (0);
}

static int
clean(/*@notnull@*/ mportInstance *mport)
{
	int ret;
	int result = MPORT_OK;

	ret = mport_clean_database(mport);
	if (ret != MPORT_OK) {
		result = ret;
	}

	ret = mport_clean_oldpackages(mport);
	if (ret != MPORT_OK) {
		result = ret;
	}

	ret = mport_clean_oldmtree(mport);
	if (ret != MPORT_OK) {
		result = ret;
	}

	ret = mport_clean_tempfiles(mport);
	if (ret != MPORT_OK) {
		result = ret;
	}

	return (result);
}

static int
audit(/*@notnull@*/ mportInstance *mport, bool dependsOn)
{
	mportPackageMeta **packs = NULL;
	mportPackageMeta **pack;

	if (mport_pkgmeta_list(mport, &packs) != MPORT_OK) {
		warnx("%s", mport_err_string());
		return (1);
	}

	if (packs == NULL) {
		fprintf(stderr, "No packages installed.\n");
		return (1);
	}

	for (pack = packs; *pack != NULL; pack++) {
		char *output = mport_audit(mport, (*pack)->name, dependsOn);
		if (output != NULL && output[0] != '\0') {
			if (mport->verbosity == MPORT_VQUIET)
				printf("%s", output);
			else
				printf("%s\n", output);
			free(output);
		}
	}

	mport_pkgmeta_vec_free(packs);

	return (0);
}

static int
audit_package(
    /*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName, bool dependsOn)
{
	mportPackageMeta **packs = lookup_package(mport, packageName);
	if (packs == NULL) {
		return (MPORT_ERR_FATAL);
	}

	mportPackageMeta **packs_orig = packs;
	while (*packs != NULL) {
		char *output = mport_audit(mport, (*packs)->name, dependsOn);
		if (output != NULL && output[0] != '\0') {
			if (mport->verbosity == MPORT_VQUIET)
				printf("%s", output);
			else
				printf("%s\n", output);
			free(output);
		}
		packs++;
	}

	mport_pkgmeta_vec_free(packs_orig);

	return (0);
}

static int
annotate_list(/*@notnull@*/ mportInstance *mport, /*@null@*/ const char *tagName)
{
	mportPackageMeta **packs = NULL;
	mportPackageMeta **packs_orig = NULL;

	if (tagName == NULL) {
		warnx("%s", "Specify tag name");
		return (1);
	}

	if (mport_pkgmeta_list(mport, &packs_orig) != MPORT_OK) {
		warnx("%s", mport_err_string());
		return mport_err_code();
	}

	if (packs_orig == NULL) {
		warnx("No packages installed.");
		return (1);
	}

	packs = packs_orig;
	while (*packs != NULL) {
		char *annotationValue = NULL;
		int result = mport_annotation_get(mport, (*packs)->name, tagName, &annotationValue);
		if (result == MPORT_OK && annotationValue != NULL) {
			if (mport->verbosity == MPORT_VQUIET)
				printf("%s\n", annotationValue);
			else
				printf("%s-%s: Tag: %s Value: %s\n", (*packs)->name,
				    (*packs)->version, tagName, annotationValue);
			free(annotationValue);
			annotationValue = NULL;
		}
		packs++;
	}

	mport_pkgmeta_vec_free(packs_orig);

	return (0);
}

static int
annotate_show(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName,
    /*@notnull@*/ const char *tagName)
{
	char *annotationValue = NULL;
	mportPackageMeta **packs = lookup_package(mport, packageName);
	if (packs == NULL) {
		return (MPORT_ERR_FATAL);
	}

	mportPackageMeta **packs_orig = packs;
	int tag_flavor = strcmp(tagName, "flavor") == 0;
	int tag_cpe = !tag_flavor && strcmp(tagName, "cpe") == 0;
	while (*packs != NULL) {
		if (tag_flavor) {
			if ((*packs)->flavor != NULL && (*packs)->flavor[0] != '\0') {
				if (mport->verbosity == MPORT_VQUIET)
					printf("%s\n", (*packs)->flavor);
				else
					printf("%s-%s: Tag: %s Value: %s\n", (*packs)->name,
					    (*packs)->version, tagName, (*packs)->flavor);
			}
		} else if (tag_cpe) {
			if ((*packs)->cpe != NULL && (*packs)->cpe[0] != '\0') {
				if (mport->verbosity == MPORT_VQUIET)
					printf("%s\n", (*packs)->cpe);
				else
					printf("%s-%s: Tag: %s Value: %s\n", (*packs)->name,
					    (*packs)->version, tagName, (*packs)->cpe);
			}
		} else {
			int result =
			    mport_annotation_get(mport, (*packs)->name, tagName, &annotationValue);
			if (result == MPORT_OK && annotationValue != NULL) {
				if (mport->verbosity == MPORT_VQUIET)
					printf("%s\n", annotationValue);
				else
					printf("%s-%s: Tag: %s Value: %s\n", (*packs)->name,
					    (*packs)->version, tagName, annotationValue);
				free(annotationValue);
				annotationValue = NULL;
			}
		}
		packs++;
	}

	mport_pkgmeta_vec_free(packs_orig);

	return (0);
}

static int
annotate_add(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName,
    /*@notnull@*/ const char *tagName, /*@notnull@*/ const char *tagValue)
{
	mportPackageMeta **packs = lookup_package(mport, packageName);
	if (packs == NULL) {
		return (MPORT_ERR_FATAL);
	}

	mportPackageMeta **packs_orig = packs;
	while (*packs != NULL) {
		int result = mport_annotation_set(mport, (*packs)->name, tagName, tagValue);
		if (result != MPORT_OK) {
			warnx("%s", mport_err_string());
		}
		packs++;
	}

	mport_pkgmeta_vec_free(packs_orig);

	return (0);
}

static int
annotate_delete(/*@notnull@*/ mportInstance *mport, /*@notnull@*/ const char *packageName,
    /*@notnull@*/ const char *tagName)
{
	mportPackageMeta **packs = lookup_package(mport, packageName);
	if (packs == NULL) {
		return (MPORT_ERR_FATAL);
	}

	mportPackageMeta **packs_orig = packs;
	while (*packs != NULL) {
		int result = mport_annotation_delete(mport, (*packs)->name, tagName);
		if (result != MPORT_OK) {
			warnx("%s", mport_err_string());
		}
		packs++;
	}

	mport_pkgmeta_vec_free(packs_orig);

	return (0);
}
