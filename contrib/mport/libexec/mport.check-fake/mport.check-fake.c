/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2025 Lucas Holt
 * Copyright (c) 2008 Chris Reinhardt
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

#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <dirent.h>
#include <err.h>
#include <locale.h>
#include <string.h>
#include <unistd.h>
#include <stddef.h>
#include <stdint.h>
#include <mport.h>
#include <mport_private.h>
#include <sysexits.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <regex.h>
#include <ftw.h>
#include <fcntl.h>
#include <stdarg.h>

static void diag(const char *fmt, ...);

#ifdef PRINT_DIAG
static void
diag(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vwarnx(fmt, ap);
	va_end(ap);
}
#else
static void
diag(const char *fmt, ...)
{
	(void)fmt;
}
#endif

static void usage(void);
static void strip_trailing_slashes(/*@notnull@*/ char *path);
static void truncate_at_whitespace(/*@notnull@*/ char *path);
static int check_fake(/*@notnull@*/ mportAssetList *, /*@notnull@*/ const char *,
    /*@notnull@*/ const char *,
    /*@null@*/ const char *);
static int grep_file(/*@notnull@*/ const char *, /*@notnull@*/ const char *);
static int run_ldd_quiet(/*@notnull@*/ const char *);
static void normalize_path(/*@notnull@*/ char *path);
static bool installed_link_target(/*@notnull@*/ const char *destdir,
    /*@notnull@*/ const char *file, /*@notnull@*/ const char *target, /*@out@*/ char *out,
    size_t outlen);
static int check_symlink(/*@notnull@*/ mportAssetList *, /*@notnull@*/ const char *destdir,
    /*@notnull@*/ const char *prefix, /*@notnull@*/ const char *file);
static bool assetlist_contains(/*@notnull@*/ mportAssetList *,
    /*@notnull@*/ const char *relative_path, /*@notnull@*/ const char *prefix);
static bool is_in_plist(/*@notnull@*/ const char *relative_path, /*@notnull@*/ const char *prefix);
static int check_missing_from_plist(/*@null@*/ const char *path,
    const struct stat *st __attribute__((unused)), int typeflag,
    struct FTW *ftwbuf __attribute__((unused)));
static void check_for_missing_files(/*@notnull@*/ const char *destdir,
    /*@notnull@*/ const char *prefix,
    /*@notnull@*/ mportAssetList *assetlist);

/* Drop trailing slashes, leaving a bare "/" alone. */
static void
strip_trailing_slashes(char *path)
{
	size_t len = strlen(path);

	while (len > 1 && path[len - 1] == '/')
		path[--len] = '\0';
}

/*
 * Sample assets may carry both a source and a destination in a single data
 * field, separated by whitespace ("@sample source target").  Only the source
 * names a file that exists in the stage directory, so trim anything from the
 * first space or tab onwards.  libmport does the same in create_primative.c,
 * bundle_read_install_pkg.c and check_preconditions.c.
 */
static void
truncate_at_whitespace(char *path)
{
	char *sp;

	for (sp = path; *sp != '\0'; sp++) {
		if (*sp == ' ' || *sp == '\t') {
			*sp = '\0';
			break;
		}
	}
}

// Global variables to hold the destdir and assetlist for comparison
static /*@null@*/ /*@observer@*/ const char *global_destdir;
static /*@null@*/ /*@observer@*/ const char *global_prefix;
static /*@null@*/ /*@observer@*/ mportAssetList *global_assetlist;

int
main(int argc, char *argv[])
{
	int ch, ret;
	const char *skip = NULL, *prefix = NULL, *destdir = NULL, *assetlistfile = NULL;
	mportAssetList *assetlist;
	FILE *fp;
	const char *chroot_path = NULL;

	(void)setlocale(LC_ALL, "");

	while ((ch = getopt(argc, argv, "c:f:d:s:p:")) != -1) {
		switch (ch) {
		case 'c':
			chroot_path = optarg;
			break;
		case 's':
			skip = optarg;
			break;
		case 'p':
			prefix = optarg;
			break;
		case 'd':
			/*
			 * Paths are built as destdir + "/..." and the symlink check
			 * compares targets against destdir as a prefix, so a
			 * trailing slash would leave "/stage//x" unmatched.
			 */
			strip_trailing_slashes(optarg);
			destdir = optarg;
			break;
		case 'f':
			assetlistfile = optarg;
			break;
		case '?':
		default:
			usage();
			break;
		}
	}

	argc -= optind;
	argv += optind;

	if (prefix == NULL || destdir == NULL || assetlistfile == NULL)
		usage();

	diag("assetlist = %s; destdir = %s; prefix = %s; skip = %s", assetlistfile, destdir, prefix,
	    skip);

	if (chroot_path != NULL) {
		if (chroot(chroot_path) == -1) {
			err(EXIT_FAILURE, "chroot failed");
		}
		if (chdir("/") == -1) {
			err(EXIT_FAILURE, "chdir failed");
		}
	}

	/* cppcheck-suppress nullPointer */
	if ((fp = fopen(assetlistfile, "r")) == NULL)
		err(EX_NOINPUT, "Could not open assetlist file %s", assetlistfile);

	if ((assetlist = mport_assetlist_new()) == NULL)
		err(EX_OSERR, "Could not not allocate assetlist");

	if (mport_parse_plistfile(fp, assetlist) != MPORT_OK)
		err(EX_DATAERR, "Invalid assetlist");

	diag("running check_fake");

	printf("Checking %s\n", destdir);
	ret = check_fake(assetlist, destdir, prefix, skip);
	check_for_missing_files(destdir, prefix, assetlist);

	if (ret == 0) {
		printf("Fake succeeded.\n");
	} else {
		printf("Fake failed.\n");
	}

	mport_assetlist_free(assetlist);

	return ret;
}

static int
run_ldd_quiet(const char *file)
{
	pid_t pid;
	int status;
	int devnull;

	pid = fork();
	if (pid < 0)
		return -1;

	if (pid == 0) {
		devnull = open("/dev/null", O_WRONLY);
		if (devnull < 0)
			_exit(127);

		if (dup2(devnull, STDOUT_FILENO) == -1)
			_exit(127);
		if (dup2(devnull, STDERR_FILENO) == -1)
			_exit(127);

		close(devnull);

		execlp("ldd", "ldd", file, (char *)NULL);
		_exit(127);
	}

	if (waitpid(pid, &status, 0) == -1)
		return -1;

	if (!WIFEXITED(status))
		return -1;

	return WEXITSTATUS(status);
}

static int
check_fake(mportAssetList *assetlist, const char *destdir, const char *prefix, const char *skip)
{
	mportAssetListEntry *e;
	char cwd[FILENAME_MAX], file[FILENAME_MAX];
	size_t destlen = strlen(destdir);
	char *anchored_skip;
	struct stat st;
	regex_t skipre;
	int ret = 0;

	diag("checking skip: %s", skip);

	if (skip != NULL) {
		diag("Compiling skip: %s", skip);

		if (asprintf(&anchored_skip, "^%s$", skip) == -1)
			err(EX_OSERR, "Could not build skip regex");

		if (regcomp(&skipre, anchored_skip, REG_EXTENDED | REG_NOSUB) != 0)
			errx(EX_DATAERR, "Could not compile skip regex");

		free(anchored_skip);
	}

	diag("Coping prefix (%s) to cwd", prefix);

	(void)strlcpy(cwd, prefix, FILENAME_MAX);

	diag("Starting loop, cwd: %s", cwd);

	STAILQ_FOREACH (e, assetlist, next) {
		/* cppcheck-suppress uninitvar */
		if (e->type == ASSET_CWD) {
			/* cppcheck-suppress uninitvar */
			if (e->data == NULL) {
				diag("Setting cwd to '%s'", prefix);
				(void)strlcpy(cwd, prefix, FILENAME_MAX);
			} else {
				diag("Setting cwd to '%s'", e->data);
				(void)strlcpy(cwd, e->data, FILENAME_MAX);
			}

			continue;
		}

		if (e->data != NULL) {
			if (e->data[0] == '/')
				(void)snprintf(file, FILENAME_MAX, "%s%s", destdir, e->data);
			else
				(void)snprintf(
				    file, FILENAME_MAX, "%s%s/%s", destdir, cwd, e->data);

			if (e->type == ASSET_SAMPLE || e->type == ASSET_SAMPLE_OWNER_MODE)
				truncate_at_whitespace(file);
		}

		if (e->type == ASSET_DIR) {
			if (e->data == NULL)
				continue;

			DIR *dir = opendir(file);
			if (dir != NULL) {
				struct dirent *entry;
				int is_empty = 1;
				while ((entry = readdir(dir)) != NULL) {
					if (strcmp(entry->d_name, ".") != 0 &&
					    strcmp(entry->d_name, "..") != 0) {
						is_empty = 0;
						break;
					}
				}
				closedir(dir);
				if (is_empty) {
					printf("    %s is an empty directory\n", file);
					// we might not want to fail here, but we should warn user.
					// ret = 1;
				}
			}

			continue;
		}

		if (e->data != NULL &&
		    (strcmp(e->data, "+CONTENTS") == 0 || strcmp(e->data, "+DESC") == 0)) {
			if (lstat(file, &st) != 0) {
				printf("    Metadata file %s is missing\n", file);
				ret = 1;
			}
			continue;
		}

		// skip sample files until we can fix the edge cases with alternate file names.
		// e->type != ASSET_SAMPLE
		if (e->type != ASSET_FILE && e->type != ASSET_FILE_OWNER_MODE &&
		    e->type != ASSET_INFO && e->type != ASSET_SAMPLE_OWNER_MODE &&
		    e->type != ASSET_SHELL && e->type != ASSET_CONFIG)
			continue;

		diag("checking %s", file);

		if (lstat(file, &st) != 0) {
			(void)snprintf(file, FILENAME_MAX, "%s/%s", cwd, e->data);

			if (e->type == ASSET_SAMPLE || e->type == ASSET_SAMPLE_OWNER_MODE)
				truncate_at_whitespace(file);

			if (lstat(file, &st) == 0) {
				(void)printf("		%s installed in %s\n", e->data, cwd);
			} else {
				(void)printf("		%s not installed.\n", e->data);
			}

			ret = 1;
			continue;
		}

		// symlink checks.
		if (S_ISLNK(st.st_mode)) {
			if (check_symlink(assetlist, destdir, prefix, file) != 0)
				ret = 1;
			continue;
		}

		/* if file matches skip continue */
		if (skip != NULL && (regexec(&skipre, e->data, 0, NULL, 0) == 0))
			continue;

		if (getenv("MPORT_SKIP_CHECK") != NULL) {
			continue;
		}

		if (S_ISREG(st.st_mode) && st.st_size == 0) {
			// we don't fail, just warn for an empty file.
			(void)printf("    %s is an empty file\n", file);
			continue;
		}

		if (e->data != NULL) {
			const char *ext = strrchr(e->data, '.'); // Find the last occurrence of '.'
			if (ext != NULL &&
			    (strcmp(ext, ".tmp") == 0 || strcmp(ext, ".bak") == 0 ||
				strcmp(ext, ".debug") == 0)) {
				printf(
				    "    %s is a temporary or debug file and should not be installed\n",
				    file);
				ret = 1;
				continue;
			}
		}

		diag("==> Grepping %s", file);
		/* grep file for fake destdir */
		if (grep_file(file, destdir)) {
			(void)printf("		%s contains the fake destdir\n", e->data);
			ret = 1;
			continue;
		}

		if (S_ISREG(st.st_mode) && access(file, X_OK) == 0) {

			if (!mport_is_elf_file(file)) {
				diag("Skipping ldd check for non-elf file: %s", file);
				continue;
			}

			if (mport_is_statically_linked(file)) {
				diag("Skipping ldd check for statically linked file: %s", file);
				continue;
			}

			// Check if the file is a shell script
			if (strstr(e->data, ".sh") != NULL) {
				diag("Skipping ldd check for shell script: %s", file);
				continue;
			} else if (strstr(e->data, ".pl") != NULL) {
				diag("Skipping ldd check for Perl script: %s", file);
				continue;
			} else if (strstr(e->data, ".py") != NULL) {
				diag("Skipping ldd check for Python script: %s", file);
				continue;
			} else if (strstr(e->data, ".rb") != NULL) {
				diag("Skipping ldd check for Ruby script: %s", file);
				continue;
			} else if (strstr(e->data, ".js") != NULL) {
				diag("Skipping ldd check for JavaScript script: %s", file);
				continue;
			} else if (strstr(e->data, ".lua") != NULL) {
				diag("Skipping ldd check for Lua script: %s", file);
				continue;
			} else if (strstr(e->data, ".php") != NULL) {
				diag("Skipping ldd check for PHP script: %s", file);
				continue;
			} else if (strstr(e->data, ".awk") != NULL) {
				diag("Skipping ldd check for AWK script: %s", file);
				continue;
			}

			// check if .la file
			if (strstr(e->data, ".la") != NULL) {
				diag("Skipping ldd check for libtool archive: %s", file);
				continue;
			}

			FILE *f = fopen(file, "r");
			if (f != NULL) {
				char shebang[3] = { 0 }; // Buffer to hold the first two characters
				if (fread(shebang, 1, 2, f) == 2 && strcmp(shebang, "#!") == 0) {
					diag("Skipping ldd check for shell script: %s", file);
					fclose(f);
					continue;
				}
				fclose(f);
			}

			char installed[FILENAME_MAX + 1];
			bool in_linux_tree = false;

			if (destlen < strlen(file)) {
				(void)strlcpy(installed, file + destlen, sizeof(installed));
				normalize_path(installed);
				in_linux_tree = mport_starts_with("/compat/linux/", installed);
			}
			if (mport_is_linux_elf(file, in_linux_tree)) {
				diag("Skipping native ldd check for Linux ELF file: %s", file);
				continue;
			}

			if (run_ldd_quiet(file) != 0) {
				(void)printf(
				    "    %s has missing or broken dependencies, or is a linux binary\n",
				    file);
				// ret = 1; need to handle linux libraries better before we can fail
				// here.
			}
		}
	}

	if (skip != NULL)
		regfree(&skipre);

	return ret;
}

static int
grep_file(const char *filename, const char *destdir)
{
	FILE *file;
	char *line, *nline;
	char *destdir_fixed;
	static regex_t regex;
	static int compiled = 0;
	size_t len;
	int ret = 0;

	diag("===> Compiling destdir: %s", destdir);

	/* Should we cache the compiled regex? */
	if (!compiled) {
		/* + is a special character, deal with it so archivers/zipios++ works */
		destdir_fixed = mport_string_replace(destdir, "+", "\\+");
		if (destdir_fixed == NULL)
			errx(EX_OSERR, "Out of memory");
		diag("===> destdir_fixed for regular expression: %s", destdir_fixed);
		if (regcomp(&regex, destdir_fixed, REG_EXTENDED | REG_NOSUB) != 0)
			errx(EX_DATAERR, "Could not compile destdir regex");
		free(destdir_fixed);
		compiled++;
	}

	if ((file = fopen(filename, "r")) == NULL)
		err(EX_SOFTWARE, "Couldn't open %s", filename);

	while ((line = fgetln(file, &len)) != NULL) {
		nline = NULL;
		/* if we end in \n just switch it to \0, otherwise we need more mem */
		if (line[len - 1] == '\n') {
			line[len - 1] = '\0';
		} else {
			nline = (char *)malloc((len + 1) * sizeof(char));
			if (nline == NULL)
				err(EX_OSERR, "Couldn't allocate nline buf");

			/* cppcheck-suppress nullPointerOutOfMemory */
			/* cppcheck-suppress nullPointerOutOfMemory */
			memcpy(nline, line, len);
			/* cppcheck-suppress nullPointerOutOfMemory */
			nline[len] = '\0';
			line = nline;
		}

		if (regexec(&regex, line, 0, NULL, 0) == 0) {
			diag("===> Match line: %s", line);
			free(nline);
			ret = 1;
			break;
		}
		free(nline);
	}

	if (ferror(file) != 0)
		err(EX_IOERR, "Error reading %s", filename);

	fclose(file);
	return ret;
}

/*
 * Collapse "//", "/./" and "/../" in an absolute path in place.  Purely
 * lexical: nothing is looked up, and ".." at the root stays at the root.
 * In particular ".." is applied to the literal preceding component without
 * following symlinks, so a target like "link/../x" is validated as the
 * literal path, which may differ from what the kernel resolves once the
 * link is installed.  Doing better would mean walking both the stage tree
 * and the live system; a spurious or missed WARN is the only consequence.
 */
static void
normalize_path(char *path)
{
	char *out = path;
	const char *in = path;

	while (*in != '\0') {
		while (*in == '/')
			in++;
		if (*in == '\0')
			break;

		const char *seg = in;
		while (*in != '\0' && *in != '/')
			in++;
		size_t seglen = (size_t)(in - seg);

		if (seglen == 1 && seg[0] == '.')
			continue;
		if (seglen == 2 && seg[0] == '.' && seg[1] == '.') {
			while (out > path && *(out - 1) != '/')
				out--;
			if (out > path)
				out--;
			continue;
		}

		*out++ = '/';
		memmove(out, seg, seglen);
		out += seglen;
	}

	if (out == path)
		*out++ = '/';
	*out = '\0';
}

/*
 * Compute the absolute path a symlink's target will have once the package
 * is installed.  file is the staged link (destdir + installed path); a
 * relative target is taken against the installed directory of the link, not
 * the stage directory, so ".." runs that climb out of the stage tree land
 * where they will on the real system.
 */
static bool
installed_link_target(
    const char *destdir, const char *file, const char *target, char *out, size_t outlen)
{
	size_t destlen = strlen(destdir);
	const char *link_path;
	int n;

	/* A bare "/" destdir adds no prefix; file is already the installed path. */
	if (destlen == 1 && destdir[0] == '/')
		destlen = 0;
	if (strncmp(file, destdir, destlen) != 0)
		return false;
	link_path = file + destlen;

	if (target[0] == '/') {
		n = snprintf(out, outlen, "%s", target);
	} else {
		const char *slash = strrchr(link_path, '/');
		int dirlen = slash == NULL ? 0 : (int)(slash - link_path);
		n = snprintf(out, outlen, "%.*s/%s", dirlen, link_path, target);
	}
	if (n < 0 || (size_t)n >= outlen)
		return false;

	normalize_path(out);
	return true;
}

/*
 * Validate one staged symlink against the layout it will have after install.
 * Returns 1 for a problem that must fail the check, 0 otherwise (warnings
 * are printed but do not fail).
 */
static int
check_symlink(mportAssetList *assetlist, const char *destdir, const char *prefix, const char *file)
{
	char target[FILENAME_MAX];
	char installed[FILENAME_MAX];
	char staged[FILENAME_MAX];
	struct stat st;
	ssize_t len;

	len = readlink(file, target, sizeof(target) - 1);
	if (len == -1) {
		(void)printf("    %s is a broken symlink\n", file);
		return 1;
	}
	target[len] = '\0';

	/*
	 * A target that names the stage directory only works on the build
	 * host; once installed it dangles.  This is the one symlink problem
	 * the fake step can be sure about.
	 */
	size_t destlen = strlen(destdir);
	if (destlen > 1 && strncmp(target, destdir, destlen) == 0 &&
	    (target[destlen] == '/' || target[destlen] == '\0')) {
		(void)printf("    %s points into the fake destdir: %s\n", file, target);
		return 1;
	}

	if (!installed_link_target(destdir, file, target, installed, sizeof(installed))) {
		(void)printf("    WARN: %s has an unresolvable target: %s\n", file, target);
		return 0;
	}

	/* shipped by this package: staged, or declared (e.g. an absolute @dir) */
	if (snprintf(staged, sizeof(staged), "%s%s", destdir, installed) < (int)sizeof(staged) &&
	    lstat(staged, &st) == 0) {
		diag("%s -> %s is staged", file, installed);
		return 0;
	}
	if (assetlist_contains(assetlist, installed, prefix)) {
		diag("%s -> %s is in the plist", file, installed);
		return 0;
	}

	/* provided by the base system or an installed dependency */
	if (lstat(installed, &st) == 0) {
		diag("%s -> %s exists outside the package", file, installed);
		return 0;
	}

	(void)printf(
	    "    WARN: %s points to %s, which is neither staged nor installed\n", file, installed);
	return 0;
}

static bool
is_in_plist(const char *relative_path, const char *prefix)
{
	return assetlist_contains(global_assetlist, relative_path, prefix);
}

static bool
assetlist_contains(mportAssetList *assetlist, const char *relative_path, const char *prefix)
{
	mportAssetListEntry *e;

	STAILQ_FOREACH (e, assetlist, next) {
		/* cppcheck-suppress uninitvar */
		if (e->data == NULL) {
			continue; // Skip entries with NULL data
		}

		/*
		 * A sample asset's data may be "source target"; only the source is
		 * staged, so compare against that alone.  Without this, every
		 * two-argument @sample entry reports its staged file as missing
		 * from the plist.
		 */
		char data[FILENAME_MAX];
		(void)strlcpy(data, e->data, sizeof(data));
		if (e->type == ASSET_SAMPLE || e->type == ASSET_SAMPLE_OWNER_MODE) {
			truncate_at_whitespace(data);
		}

		// Check for an exact match (absolute path)
		if (strcmp(data, relative_path) == 0) {
			return true;
		}

		// Check for a match relative to the prefix
		char prefixed_path[FILENAME_MAX];
		snprintf(prefixed_path, sizeof(prefixed_path), "%s/%s", prefix, data);
		if (strcmp(prefixed_path, relative_path) == 0) {
			return true;
		}
	}

	return false;
}

/*
 * Returns true for files that should never be required in the plist:
 *   - info/dir generated by indexinfo(1)
 *   - *.orig backup files left by patch(1)
 */
static bool
should_skip_plist_check(const char *relative_path)
{
	if (strcmp(relative_path, "/usr/local/share/info/dir") == 0)
		return true;

	const char *ext = strrchr(relative_path, '.');
	if (ext != NULL && strcmp(ext, ".orig") == 0)
		return true;

	return false;
}

static int
check_missing_from_plist(const char *path, const struct stat *st __attribute__((unused)),
    int typeflag, struct FTW *ftwbuf __attribute__((unused)))
{
	if (path == NULL) {
		(void)fprintf(stderr, "Error: nftw provided a NULL path\n");
		return 0;
	}

	// Skip directories; only check files
	if (typeflag == FTW_D || typeflag == FTW_DP) {
		return 0;
	}

	if (strncmp(path, global_destdir, strlen(global_destdir)) != 0) {
		(void)fprintf(stderr, "Error: Path '%s' does not start with destdir '%s'\n", path,
		    global_destdir);
		return 0;
	}

	// Get the relative path of the file
	const char *relative_path = path + strlen(global_destdir);

	if (should_skip_plist_check(relative_path))
		return 0;

	// Check if the file is in the plist
	if (!is_in_plist(relative_path, global_prefix)) {
		(void)printf("    %s is missing from the plist\n", relative_path);
	}

	return 0;
}

static void
check_for_missing_files(const char *destdir, const char *prefix, mportAssetList *assetlist)
{
	global_destdir = destdir;
	global_prefix = prefix;
	global_assetlist = assetlist;

	if (global_destdir == NULL || global_prefix == NULL) {
		(void)fprintf(
		    stderr, "Error: global_destdir or global_prefix is not initialized\n");
		exit(EXIT_FAILURE);
	}

	(void)printf(
	    "Checking for missing files. NOTE: may have false positives if plist uses @cwd\n");

	// Use nftw to traverse the destdir
	if (nftw(destdir, check_missing_from_plist, 10, FTW_PHYS) == -1) {
		perror("nftw");
		exit(EXIT_FAILURE);
	}
}

static void
usage(void)
{
	errx(EX_USAGE,
	    "Usage: mport.check-fake [-s skip] [-c <chroot directory>] <-f plistfile> <-d destdir> <-p prefix>");
}
