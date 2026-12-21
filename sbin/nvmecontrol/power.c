/*-
 * Copyright (c) 2016 Netflix, Inc.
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
#include <sys/param.h>
#include <sys/ioccom.h>

#include <ctype.h>
#include <err.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sysexits.h>
#include <unistd.h>

#include "nvmecontrol.h"
#include "power_apst.h"

_Static_assert(sizeof(struct nvme_power_state) == 256 / NBBY,
	       "nvme_power_state size wrong");

static struct options {
	bool		list;
	const char	*apst;
	const char	*apst_data;
	const char	*apst_limit;
	const char	*power;
	const char	*workload;
	const char	*dev;
} opt;

static uint32_t
power_number(const char *str, char **end, int base, uint32_t max,
    const char *name)
{
	unsigned long long value;
	char *tail;

	value = strtoull(str, &tail, base);
	if (!isdigit((unsigned char)*str) || (end == NULL && *tail != '\0') ||
	    value > max)
		errx(EX_USAGE, "%s must be between 0 and %u", name, max);
	if (end != NULL)
		*end = tail;
	return (value);
}

static void
power_list_one(int i, struct nvme_power_state *nps)
{
	int mpower, apower, ipower;
	uint8_t mps, nops, aps, apw;

	mps = (nps->mps_nops >> NVME_PWR_ST_MPS_SHIFT) &
		NVME_PWR_ST_MPS_MASK;
	nops = (nps->mps_nops >> NVME_PWR_ST_NOPS_SHIFT) &
		NVME_PWR_ST_NOPS_MASK;
	apw = (nps->apw_aps >> NVME_PWR_ST_APW_SHIFT) &
		NVME_PWR_ST_APW_MASK;
	aps = (nps->apw_aps >> NVME_PWR_ST_APS_SHIFT) &
		NVME_PWR_ST_APS_MASK;

	mpower = nps->mp;
	if (mps == 0)
		mpower *= 100;
	ipower = nps->idlp;
	if (nps->ips == 1)
		ipower *= 100;
	apower = nps->actp;
	if (aps == 1)
		apower *= 100;
	printf("%2d: %2d.%04dW%c %3d.%03dms %3d.%03dms %2d %2d %2d %2d %2d.%04dW %2d.%04dW %d\n",
	       i, mpower / 10000, mpower % 10000,
	       nops ? '*' : ' ', nps->enlat / 1000, nps->enlat % 1000,
	       nps->exlat / 1000, nps->exlat % 1000, nps->rrt, nps->rrl,
	       nps->rwt, nps->rwl, ipower / 10000, ipower % 10000,
	       apower / 10000, apower % 10000, apw);
}

static void
power_list(struct nvme_controller_data *cdata)
{
	int i;

	printf("\nPower States Supported: %d\n\n", cdata->npss + 1);
	printf(" #   Max pwr  Enter Lat  Exit Lat RT RL WT WL Idle Pwr  Act Pwr Workload\n");
	printf("--  --------  --------- --------- -- -- -- -- -------- -------- --\n");
	for (i = 0; i <= cdata->npss; i++)
		power_list_one(i, &cdata->power_state[i]);
}

static void
power_set(int fd, int power_val, int workload, int perm)
{
	struct nvme_pt_command	pt;
	uint32_t p;

	p = perm ? (1u << 31) : 0;
	memset(&pt, 0, sizeof(pt));
	pt.cmd.opc = NVME_OPC_SET_FEATURES;
	pt.cmd.cdw10 = htole32(NVME_FEAT_POWER_MANAGEMENT | p);
	pt.cmd.cdw11 = htole32(power_val | (workload << 5));

	if (ioctl(fd, NVME_PASSTHROUGH_CMD, &pt) < 0)
		err(EX_IOERR, "set feature power mgmt request failed");

	if (nvme_completion_is_error(&pt.cpl))
		errx(EX_IOERR, "set feature power mgmt request returned error");
}

static void
power_show(int fd)
{
	struct nvme_pt_command	pt;

	memset(&pt, 0, sizeof(pt));
	pt.cmd.opc = NVME_OPC_GET_FEATURES;
	pt.cmd.cdw10 = htole32(NVME_FEAT_POWER_MANAGEMENT);

	if (ioctl(fd, NVME_PASSTHROUGH_CMD, &pt) < 0)
		err(EX_IOERR, "get feature power mgmt request failed");

	if (nvme_completion_is_error(&pt.cpl))
		errx(EX_IOERR, "get feature power mgmt request returned error");

	printf("Current Power State is %d\n", pt.cpl.cdw0 & 0x1F);
	printf("Current Workload Hint is %d\n", pt.cpl.cdw0 >> 5);
}

static bool
power_apst_cmd(int fd, bool set, bool enable, uint64_t *data)
{
	struct nvme_pt_command pt = { 0 };

	pt.cmd.opc = set ? NVME_OPC_SET_FEATURES : NVME_OPC_GET_FEATURES;
	pt.cmd.cdw10 = htole32(NVME_FEAT_AUTONOMOUS_POWER_STATE_TRANSITION);
	pt.cmd.cdw11 = htole32(enable);
	pt.buf = data;
	pt.len = APST_STATES * sizeof(*data);
	pt.is_read = !set;

	if (ioctl(fd, NVME_PASSTHROUGH_CMD, &pt) < 0)
		err(EX_IOERR, "APST %s command failed", set ? "set" : "get");
	if (nvme_completion_is_error(&pt.cpl))
		errx(EX_IOERR, "APST %s command returned error",
		    set ? "set" : "get");
	return ((pt.cpl.cdw0 & 1) != 0);
}

static unsigned int
power_apst_parse(const char *str, uint64_t *data)
{
	char *end;
	unsigned int i;
	uint32_t target, idle;

	for (i = 0; i < APST_STATES; i++) {
		target = power_number(str, &end, 10, APST_STATES - 1, "ITPS");
		if (*end != ':')
			errx(EX_USAGE, "expected target:idle");
		idle = power_number(end + 1, &end, 10, APST_MAX_IDLE, "ITPT");
		if ((idle == 0 && target != 0) || (idle != 0 && target <= i))
			errx(EX_USAGE, "expected a deeper state and positive "
			    "idle time or 0:0 for state %u", i);
		data[i] = apst_entry(target, idle);
		if (*end == '\0')
			return (i + 1);
		if (*end != ',')
			errx(EX_USAGE, "expected comma between APST entries");
		str = end + 1;
	}
	errx(EX_USAGE, "too many APST entries");
}

static void
power_apst_show(int fd)
{
	uint64_t data[APST_STATES] = { 0 };
	uint32_t entry;
	unsigned int i, num;
	bool enabled;

	enabled = power_apst_cmd(fd, false, false, data);
	printf("APST %s\n", enabled ? "enabled" : "disabled");
	num = nitems(data);
	while (num > 0 && data[num - 1] == 0)
		num--;
	if (num == 0)
		return;
	printf("\n #  ITPS        ITPT         Hex\n");
	printf("--  ----  ----------  ----------\n");
	for (i = 0; i < num; i++) {
		entry = le64toh(data[i]);
		printf("%2u: %4u  %8ums  %#10x\n",
		    i, (entry & 0xf8) >> 3, entry >> 8, entry);
	}
}

static void
power(const struct cmd *f, int argc, char *argv[])
{
	struct nvme_controller_data cdata;
	uint64_t data[APST_STATES] = { 0 };
	char *path;
	uint32_t limit, mode, nsid, workload;
	unsigned int count, i, target;
	int fd;
	bool apst, enable, supported;

	if (arg_parse(argc, argv, f))
		return;

	apst = opt.apst != NULL || opt.apst_data != NULL ||
	    opt.apst_limit != NULL;
	if (optind != argc || (opt.list && (apst || opt.power != NULL)) ||
	    (apst && opt.power != NULL) ||
	    (opt.apst_data != NULL && opt.apst_limit != NULL) ||
	    (opt.workload != NULL && opt.power == NULL))
		arg_help(argc, argv, f);

	enable = opt.apst != NULL &&
	    power_number(opt.apst, NULL, 10, 1, "APST");
	count = opt.apst_data == NULL ? 0 :
	    power_apst_parse(opt.apst_data, data);
	limit = opt.apst_limit == NULL ? 0 :
	    power_number(opt.apst_limit, NULL, 10, UINT32_MAX, "APST limit");
	mode = opt.power == NULL ? 0 :
	    power_number(opt.power, NULL, 0, 31, "power state");
	workload = opt.workload == NULL ? 0 :
	    power_number(opt.workload, NULL, 0, 7, "workload hint");

	open_dev(opt.dev, &fd, 1, 1);
	get_nsid(fd, &path, &nsid);
	if (nsid != 0) {
		close(fd);
		open_dev(path, &fd, 1, 1);
	}
	free(path);

	if (read_controller_data(fd, &cdata))
		errx(EX_IOERR, "Identify request failed");
	if (cdata.npss >= nitems(cdata.power_state))
		errx(EX_UNAVAILABLE, "too many controller power states");
	supported = NVMEV(NVME_CTRLR_DATA_APSTA_APST_SUPP, cdata.apsta);
	if (opt.list)
		power_list(&cdata);
	else if (opt.power != NULL) {
		if (mode > cdata.npss)
			errx(EX_USAGE, "unsupported power state %u", mode);
		power_set(fd, mode, workload, 0);
	} else if (apst) {
		if (!supported)
			errx(EX_UNAVAILABLE, "APST not supported");
		if (count > (unsigned int)cdata.npss + 1)
			errx(EX_USAGE, "too many APST entries for controller");
		for (i = 0; i < count; i++) {
			target = (le64toh(data[i]) >> 3) & 0x1f;
			if (target != 0 && (target > cdata.npss ||
			    !apst_non_operational(&cdata.power_state[target])))
				errx(EX_USAGE, "invalid APST target %u",
				    target);
		}
		if (opt.apst_limit != NULL)
			apst_generate(&cdata, data, limit);

		/* Get Features always transfers the full table. */
		if (opt.apst == NULL) {
			uint64_t current[APST_STATES] = { 0 };

			enable = power_apst_cmd(fd, false, false, current);
		} else if (opt.apst_data == NULL && opt.apst_limit == NULL)
			power_apst_cmd(fd, false, false, data);
		power_apst_cmd(fd, true, enable, data);
	} else {
		power_show(fd);
		if (supported)
			power_apst_show(fd);
	}
	close(fd);
	exit(0);
}

static const struct opts power_opts[] = {
#define OPT(l, s, t, opt, addr, desc) { l, s, t, &opt.addr, desc }
	OPT("apst", 'a', arg_string, opt, apst,
	    "Disable (0) or enable (1) APST"),
	OPT("data", 'd', arg_string, opt, apst_data,
	    "Set APST entries as target:idle[,target:idle ...]"),
	OPT("limit", 'm', arg_string, opt, apst_limit,
	    "Generate APST entries with a latency limit in ms"),
	OPT("list", 'l', arg_none, opt, list,
	    "List the valid power states"),
	OPT("power", 'p', arg_string, opt, power,
	    "Set the power state"),
	OPT("workload", 'w', arg_string, opt, workload,
	    "Set the workload hint"),
	{ NULL, 0, arg_none, NULL, NULL }
};
#undef OPT

static const struct args power_args[] = {
	{ arg_string, &opt.dev, "controller-id|namespace-id" },
	{ arg_none, NULL, NULL },
};

static struct cmd power_cmd = {
	.name = "power",
	.fn = power,
	.descr = "Manage power states for the drive",
	.ctx_size = sizeof(opt),
	.opts = power_opts,
	.args = power_args,
};

CMD_COMMAND(power_cmd);
