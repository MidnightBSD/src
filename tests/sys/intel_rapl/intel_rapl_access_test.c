/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Lucas Holt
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

#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <atf-c.h>

static void
check_access(const char *name, size_t expected_size, const struct passwd *pw)
{
	uint64_t value;
	size_t size;
	pid_t pid;
	int status;

	size = sizeof(value);
	ATF_REQUIRE_MSG(sysctlbyname(name, &value, &size, NULL, 0) == 0,
	    "root cannot read %s: %s", name, strerror(errno));
	ATF_REQUIRE_EQ(size, expected_size);

	pid = fork();
	ATF_REQUIRE_MSG(pid != -1, "fork: %s", strerror(errno));
	if (pid == 0) {
		if (setgroups(0, NULL) != 0 || setgid(pw->pw_gid) != 0 ||
		    setuid(pw->pw_uid) != 0)
			_exit(2);
		size = sizeof(value);
		if (sysctlbyname(name, &value, &size, NULL, 0) != -1 ||
		    errno != EPERM)
			_exit(1);
		_exit(0);
	}
	ATF_REQUIRE_EQ(waitpid(pid, &status, 0), pid);
	ATF_REQUIRE_MSG(WIFEXITED(status), "child did not exit normally");
	ATF_REQUIRE_MSG(WEXITSTATUS(status) != 2,
	    "could not drop privileges to nobody");
	ATF_CHECK_MSG(WEXITSTATUS(status) == 0,
	    "%s did not reject an unprivileged read with EPERM", name);
}

ATF_TC(telemetry_privilege);
ATF_TC_HEAD(telemetry_privilege, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "RAPL telemetry requires system PMC privilege on every package");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(telemetry_privilege, tc)
{
	struct passwd *pw;
	int root[CTL_MAXNAME], next[CTL_MAXNAME], query[CTL_MAXNAME + 2];
	char name[128], telemetry[128], *suffix;
	size_t rootlen, nextlen, querylen, size;
	unsigned int packages;
	int error, len;

	rootlen = nitems(root);
	if (sysctlnametomib("dev.intel_rapl", root, &rootlen) != 0) {
		if (errno == ENOENT)
			atf_tc_skip("intel_rapl is not attached");
		atf_tc_fail("sysctlnametomib: %s", strerror(errno));
	}
	pw = getpwnam("nobody");
	ATF_REQUIRE_MSG(pw != NULL, "nobody account is unavailable");
	ATF_REQUIRE(pw->pw_uid != 0);

	query[0] = CTL_SYSCTL;
	query[1] = CTL_SYSCTL_NEXT;
	memcpy(query + 2, root, rootlen * sizeof(root[0]));
	querylen = rootlen + 2;
	packages = 0;
	for (;;) {
		size = sizeof(next);
		error = sysctl(query, querylen, next, &size, NULL, 0);
		if (error != 0 && errno == ENOENT)
			break;
		ATF_REQUIRE_MSG(error == 0, "sysctl next: %s",
		    strerror(errno));
		ATF_REQUIRE(size <= sizeof(next));
		ATF_REQUIRE(size % sizeof(next[0]) == 0);
		nextlen = size / sizeof(next[0]);
		if (nextlen < rootlen ||
		    memcmp(next, root, rootlen * sizeof(root[0])) != 0)
			break;

		query[1] = CTL_SYSCTL_NAME;
		memcpy(query + 2, next, size);
		querylen = nextlen + 2;
		size = sizeof(name);
		ATF_REQUIRE_MSG(sysctl(query, querylen, name, &size,
		    NULL, 0) == 0, "sysctl name: %s", strerror(errno));
		ATF_REQUIRE(size > 0 && size <= sizeof(name));
		ATF_REQUIRE(name[size - 1] == '\0');
		query[1] = CTL_SYSCTL_NEXT;

		suffix = strrchr(name, '.');
		if (suffix == NULL || strcmp(suffix, ".package") != 0)
			continue;
		*suffix = '\0';
		len = snprintf(telemetry, sizeof(telemetry), "%s.energy_uj",
		    name);
		ATF_REQUIRE(len > 0 && (size_t)len < sizeof(telemetry));
		check_access(telemetry, sizeof(uint64_t), pw);
		len = snprintf(telemetry, sizeof(telemetry), "%s.power_mw",
		    name);
		ATF_REQUIRE(len > 0 && (size_t)len < sizeof(telemetry));
		check_access(telemetry, sizeof(uint32_t), pw);
		packages++;
	}
	if (packages == 0)
		atf_tc_skip("no intel_rapl packages are attached");
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, telemetry_privilege);
	return (atf_no_error());
}
