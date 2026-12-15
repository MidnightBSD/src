/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The MidnightBSD Project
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

/*
 * Service jails for native units.
 *
 * rc.subr(8) runs a service in a jail named svcj-<name> when
 * <name>_svcj is YES, or svcj_all_enable is YES and the service does
 * not opt out.  This does the same for native daemon units: the jail is
 * created here, in prowld, before the job is forked, and every process
 * of the job (start_pre, the daemon, its commands, stop_post) attaches
 * to it.  It is removed once the job has ended.
 *
 * The jail has the parameters rc.subr gives "jail -c" (path=/,
 * host=inherit, no devfs) plus persist, since it exists before any
 * process is in it.  The option table below must be kept in step with
 * the one in run_rc_command() in libexec/rc/rc.subr.
 */

#include <sys/param.h>
#include <sys/jail.h>
#include <sys/sysctl.h>
#include <sys/user.h>

#include <ctype.h>
#include <errno.h>
#include <jail.h>
#include <libutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "prowld.h"

/* What a service jail option asks for */
#define SJ_IP4		0x0001	/* ip4=inherit, or new with addresses */
#define SJ_IP6		0x0002
#define SJ_RESV_PORTS	0x0004
#define SJ_RAW_SOCKETS	0x0008
#define SJ_SOCKET_AF	0x0010
#define SJ_MLOCK	0x0020
#define SJ_NFSD		0x0040
#define SJ_ROUTING	0x0080
#define SJ_SETAUDIT	0x0100
#define SJ_SETTIME	0x0200
#define SJ_VMM		0x0400
#define SJ_SYSV_INHERIT	0x0800
#define SJ_SYSV_NEW	0x1000

static const struct {
	const char	*name;
	unsigned	 flags;
} svcj_options[] = {
	{ "mlock",	SJ_MLOCK },
	{ "netv4",	SJ_IP4 | SJ_RESV_PORTS },
	{ "netv6",	SJ_IP6 | SJ_RESV_PORTS },
	{ "net_basic",	SJ_IP4 | SJ_IP6 | SJ_RESV_PORTS },
	{ "net_raw",	SJ_RAW_SOCKETS },
	{ "net_all",	SJ_SOCKET_AF | SJ_RAW_SOCKETS | SJ_RESV_PORTS |
			SJ_IP4 | SJ_IP6 },
	{ "nfsd",	SJ_NFSD },
	{ "routing",	SJ_ROUTING },
	{ "setaudit",	SJ_SETAUDIT },
	{ "settime",	SJ_SETTIME },
	{ "sysvipc",	SJ_SYSV_INHERIT },
	{ "sysvipcnew",	SJ_SYSV_NEW },
	{ "vmm",	SJ_VMM },
};

/* Boolean parameters that an option switches on */
static const struct {
	unsigned	 flag;
	const char	*param;
} svcj_allow[] = {
	{ SJ_RESV_PORTS,	"allow.reserved_ports" },
	{ SJ_RAW_SOCKETS,	"allow.raw_sockets" },
	{ SJ_SOCKET_AF,		"allow.socket_af" },
	{ SJ_MLOCK,		"allow.mlock" },
	{ SJ_NFSD,		"allow.nfsd" },
	{ SJ_ROUTING,		"allow.routing" },
	{ SJ_SETAUDIT,		"allow.setaudit" },
	{ SJ_SETTIME,		"allow.settime" },
	{ SJ_VMM,		"allow.vmm" },
};

/* Fixed parameters, IP, the allow flags, enforce_statfs and SysV IPC */
#define SVCJ_PARAMS_MAX	(5 + 4 + nitems(svcj_allow) + 1 + 3)
#define SVCJ_ADDRS_LEN	1024

/*
 * The name in the service jail variables and the jail's name: the rc.d
 * script's $name, which is rc_name unless the unit says otherwise.
 */
static const char *
svcj_base(const job_t *job)
{
	return (job->svcj_name[0] != '\0' ? job->svcj_name : job->rc_name);
}

/*
 * Should this run of the job be in a service jail?  As in rc.subr, an
 * rc.conf <name>_svcj decides, and without one svcj_all_enable does.
 * A unit with svcj = "no" never is (rc.d: <name>_svcj="NO"), and one
 * with svcj = "explicit" only when <name>_svcj asks for it (rc.d:
 * : ${<name>_svcj:="NO"}).
 */
bool
svcj_wanted(const job_t *job)
{
	char var[PROWL_LABEL_MAX + sizeof("_svcj")];
	char val[64];
	int n;

	if (job->svcj_mode == SVCJ_NEVER || job->rc_name[0] == '\0')
		return (false);
	n = snprintf(var, sizeof(var), "%s_svcj", svcj_base(job));
	if (n < 0 || (size_t)n >= sizeof(var))
		return (false);
	if (rcconf_job_var(svcj_base(job), var, val, sizeof(val)) &&
	    val[0] != '\0')
		return (rcconf_value_yes(val));
	if (job->svcj_mode == SVCJ_EXPLICIT)
		return (false);
	return (rcconf_var_get("svcj_all_enable", val, sizeof(val)) &&
	    rcconf_value_yes(val));
}

/*
 * svcj-<name>, or svcj-<name>_<instance> for an instance of a
 * template, which would otherwise share its jail with every other
 * instance.  A "." would make a child jail name, so anything that is
 * not a letter, digit, "-" or "_" becomes "_".
 */
static int
svcj_jail_name(const job_t *job, char *buf, size_t sz)
{
	int n;

	if (job->template_instance != NULL)
		n = snprintf(buf, sz, "svcj-%s_%s", svcj_base(job),
		    job->template_instance);
	else
		n = snprintf(buf, sz, "svcj-%s", svcj_base(job));
	if (n < 0 || (size_t)n >= sz)
		return (-1);
	for (char *p = buf; *p != '\0'; p++)
		if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_')
			*p = '_';
	return (0);
}

/* Split <name>_svcj_ipaddrs into comma-separated IPv4 and IPv6 lists. */
static int
svcj_split_addrs(const job_t *job, const char *addrs, char *ip4, char *ip6)
{
	char copy[SVCJ_ADDRS_LEN];
	char *p, *a;

	ip4[0] = ip6[0] = '\0';
	if (strlcpy(copy, addrs, sizeof(copy)) >= sizeof(copy)) {
		prowl_log(LOG_ERR, "job %s: %s_svcj_ipaddrs is too long",
		    job->label, svcj_base(job));
		return (-1);
	}
	p = copy;
	while ((a = strsep(&p, " \t")) != NULL) {
		char *list;

		if (*a == '\0')
			continue;
		list = strchr(a, ':') != NULL ? ip6 : ip4;
		if ((list[0] != '\0' &&
		    strlcat(list, ",", SVCJ_ADDRS_LEN) >= SVCJ_ADDRS_LEN) ||
		    strlcat(list, a, SVCJ_ADDRS_LEN) >= SVCJ_ADDRS_LEN) {
			prowl_log(LOG_ERR, "job %s: %s_svcj_ipaddrs is too "
			    "long", job->label, svcj_base(job));
			return (-1);
		}
	}
	return (0);
}

/* Turn the option words into SJ_* flags; -1 if they cannot be used. */
static int
svcj_parse_options(const job_t *job, const char *opts, unsigned *flagsp)
{
	char copy[PROWL_SVCJ_OPTS_LEN];
	char *p, *w;
	unsigned flags = 0;
	int sysv = 0;
	size_t i;

	if (strlcpy(copy, opts, sizeof(copy)) >= sizeof(copy)) {
		prowl_log(LOG_ERR, "job %s: %s_svcj_options is too long",
		    job->label, svcj_base(job));
		return (-1);
	}
	p = copy;
	while ((w = strsep(&p, " \t")) != NULL) {
		if (*w == '\0')
			continue;
		for (i = 0; i < nitems(svcj_options); i++)
			if (strcmp(w, svcj_options[i].name) == 0)
				break;
		if (i == nitems(svcj_options)) {
			/* rc.subr reports it and goes on */
			prowl_log(LOG_WARNING, "job %s: unknown service jail "
			    "option: %s", job->label, w);
			continue;
		}
		if (svcj_options[i].flags & (SJ_SYSV_INHERIT | SJ_SYSV_NEW))
			sysv++;
		flags |= svcj_options[i].flags;
	}
	if (sysv > 1) {
		prowl_log(LOG_ERR, "job %s: more than one sysvipc option is "
		    "specified in %s_svcj_options: %s", job->label,
		    svcj_base(job), opts);
		return (-1);
	}
	*flagsp = flags;
	return (0);
}

/* True if some process is in jail jid; on error, assume there is. */
static bool
svcj_jail_busy(int jid)
{
	struct kinfo_proc *kp;
	bool busy = false;
	int cnt, i;

	kp = kinfo_getallproc(&cnt);
	if (kp == NULL)
		return (true);
	for (i = 0; i < cnt; i++) {
		if (kp[i].ki_jid == jid) {
			busy = true;
			break;
		}
	}
	free(kp);
	return (busy);
}

/* Add one parameter; on failure the caller frees the n already set. */
static int
svcj_param(struct jailparam *jp, unsigned *np, const char *name,
    const char *value)
{
	if (*np >= SVCJ_PARAMS_MAX) {
		(void)strlcpy(jail_errmsg, "too many parameters",
		    JAIL_ERRMSGLEN);
		return (-1);
	}
	if (jailparam_init(&jp[*np], name) == -1)
		return (-1);
	(*np)++;
	return (jailparam_import(&jp[*np - 1], value));
}

/*
 * Create the job's service jail in the parent, before the fork.  On
 * success job->svcj_jid names it; -1 means the job must not start.
 */
int
svcj_create(job_t *job)
{
	struct jailparam jp[SVCJ_PARAMS_MAX];
	char name[PROWL_LABEL_MAX];
	char opts[PROWL_SVCJ_OPTS_LEN];
	char addrs[SVCJ_ADDRS_LEN];
	char ip4[SVCJ_ADDRS_LEN], ip6[SVCJ_ADDRS_LEN];
	char var[PROWL_LABEL_MAX + sizeof("_svcj_ipaddrs")];
	const char *ipmode;
	unsigned flags, n;
	bool inet, inet6;
	int jid, error;
	size_t i;

	/* A jail kept by an earlier run of this job is not reused */
	svcj_remove(job);
	if (svcj_jail_name(job, name, sizeof(name)) == -1) {
		prowl_log(LOG_ERR, "job %s: service jail name too long",
		    job->label);
		return (-1);
	}

	/* rc.subr's : ${<name>_svcj_options:=<default>} */
	n = (unsigned)snprintf(var, sizeof(var), "%s_svcj_options",
	    svcj_base(job));
	if (n >= sizeof(var))
		return (-1);
	if (!rcconf_job_var(svcj_base(job), var, opts, sizeof(opts)) ||
	    opts[0] == '\0')
		strlcpy(opts, job->svcj_options, sizeof(opts));
	if (svcj_parse_options(job, opts, &flags) == -1)
		return (-1);

	n = (unsigned)snprintf(var, sizeof(var), "%s_svcj_ipaddrs",
	    svcj_base(job));
	if (n >= sizeof(var))
		return (-1);
	if (!rcconf_job_var(svcj_base(job), var, addrs, sizeof(addrs)))
		addrs[0] = '\0';
	if (svcj_split_addrs(job, addrs, ip4, ip6) == -1)
		return (-1);
	ipmode = ip4[0] != '\0' || ip6[0] != '\0' ? "new" : "inherit";
	inet = feature_present("inet");
	inet6 = feature_present("inet6");
	if (!inet && ip4[0] != '\0')
		prowl_log(LOG_WARNING, "job %s: %s_svcj_ipaddrs has an IPv4 "
		    "address, but IPv4 is not enabled in the kernel; it is "
		    "ignored", job->label, svcj_base(job));
	if (!inet6 && ip6[0] != '\0')
		prowl_log(LOG_WARNING, "job %s: %s_svcj_ipaddrs has an IPv6 "
		    "address, but IPv6 is not enabled in the kernel; it is "
		    "ignored", job->label, svcj_base(job));

	/* A jail left over from before a reroot has no process: replace it */
	jid = jail_getid(name);
	if (jid > 0) {
		if (svcj_jail_busy(jid)) {
			prowl_log(LOG_ERR, "job %s: jail %s already exists",
			    job->label, name);
			return (-1);
		}
		if (jail_remove(jid) == -1 && errno != EINVAL) {
			prowl_log(LOG_ERR, "job %s: cannot remove stale jail "
			    "%s: %m", job->label, name);
			return (-1);
		}
	}

	n = 0;
	error = 0;
	if (svcj_param(jp, &n, "name", name) == -1 ||
	    svcj_param(jp, &n, "path", "/") == -1 ||
	    svcj_param(jp, &n, "host", "inherit") == -1 ||
	    svcj_param(jp, &n, "persist", "true") == -1)
		error = -1;
	if (error == 0 && inet && ip4[0] != '\0' &&
	    svcj_param(jp, &n, "ip4.addr", ip4) == -1)
		error = -1;
	if (error == 0 && inet && (flags & SJ_IP4) &&
	    svcj_param(jp, &n, "ip4", ipmode) == -1)
		error = -1;
	if (error == 0 && inet6 && ip6[0] != '\0' &&
	    svcj_param(jp, &n, "ip6.addr", ip6) == -1)
		error = -1;
	if (error == 0 && inet6 && (flags & SJ_IP6) &&
	    svcj_param(jp, &n, "ip6", ipmode) == -1)
		error = -1;
	for (i = 0; error == 0 && i < nitems(svcj_allow); i++)
		if ((flags & svcj_allow[i].flag) &&
		    svcj_param(jp, &n, svcj_allow[i].param, "true") == -1)
			error = -1;
	if (error == 0 && (flags & SJ_NFSD) &&
	    svcj_param(jp, &n, "enforce_statfs", "1") == -1)
		error = -1;
	if (error == 0 && (flags & (SJ_SYSV_INHERIT | SJ_SYSV_NEW))) {
		const char *v = (flags & SJ_SYSV_NEW) ? "new" : "inherit";

		if (svcj_param(jp, &n, "sysvmsg", v) == -1 ||
		    svcj_param(jp, &n, "sysvsem", v) == -1 ||
		    svcj_param(jp, &n, "sysvshm", v) == -1)
			error = -1;
	}
	if (error == 0) {
		jid = jailparam_set(jp, n, JAIL_CREATE);
		if (jid == -1)
			error = -1;
	}
	if (error == -1)
		prowl_log(LOG_ERR, "job %s: cannot create service jail %s: %s",
		    job->label, name, jail_errmsg);
	jailparam_free(jp, n);
	if (error == -1)
		return (-1);

	job->svcj_jid = jid;
	prowl_log(LOG_INFO, "job %s: service jail %s is jid %d", job->label,
	    name, jid);
	return (0);
}

/* Remove the job's service jail, and with it anything still in it. */
void
svcj_remove(job_t *job)
{
	if (job->svcj_jid <= 0)
		return;
	if (jail_remove(job->svcj_jid) == -1 && errno != EINVAL)
		prowl_log(LOG_WARNING, "job %s: cannot remove service jail "
		    "%d: %m", job->label, job->svcj_jid);
	job->svcj_jid = -1;
}
