/*-
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>
#include <sys/ioccom.h>

#include <dev/nvme/nvme.h>

#include <atf-c.h>
#include <stdbool.h>
#include <stdint.h>

#include "../power_apst.h"

ATF_TC_WITHOUT_HEAD(apst_latency);
ATF_TC_BODY(apst_latency, tc)
{
	struct nvme_controller_data cd = { 0 };
	uint64_t data[APST_STATES] = { 0 };

	cd.npss = 4;
	cd.power_state[2].mps_nops = 1 << NVME_PWR_ST_NOPS_SHIFT;
	cd.power_state[2].enlat = 1;
	cd.power_state[3].mps_nops = 1 << NVME_PWR_ST_NOPS_SHIFT;
	cd.power_state[3].enlat = 1001;
	cd.power_state[4].mps_nops = 1 << NVME_PWR_ST_NOPS_SHIFT;
	cd.power_state[4].enlat = 400;
	cd.power_state[4].exlat = 600;
	apst_generate(&cd, data, 1);

	/* Skip operational state 1 and over-limit state 3. */
	ATF_CHECK_EQ(0x110, le64toh(data[0]));
	ATF_CHECK_EQ(0x110, le64toh(data[1]));
	ATF_CHECK_EQ(0x3220, le64toh(data[2]));
	ATF_CHECK_EQ(0x3220, le64toh(data[3]));
	ATF_CHECK_EQ(0, data[4]);
}

ATF_TC_WITHOUT_HEAD(apst_bounds);
ATF_TC_BODY(apst_bounds, tc)
{
	struct nvme_controller_data cd = { 0 };
	uint64_t data[APST_STATES] = { 0 };

	cd.npss = 31;
	cd.power_state[31].mps_nops = 1 << NVME_PWR_ST_NOPS_SHIFT;
	cd.power_state[31].enlat = UINT32_MAX;
	cd.power_state[31].exlat = 1;
	apst_generate(&cd, data, 100);
	ATF_CHECK_EQ(0, data[0]);
	apst_generate(&cd, data, UINT32_MAX);
	ATF_CHECK_EQ(0xfffffff8U, le64toh(data[0]));
	ATF_CHECK_EQ(0xfffffff8U, le64toh(data[30]));
	ATF_CHECK_EQ(0, data[31]);
}

ATF_TP_ADD_TCS(tp)
{

	ATF_TP_ADD_TC(tp, apst_latency);
	ATF_TP_ADD_TC(tp, apst_bounds);
	return (atf_no_error());
}
