/*-
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>
#include <sys/ioccom.h>

#include <dev/nvme/nvme.h>

#include <atf-c.h>
#include <stddef.h>

ATF_TC_WITHOUT_HEAD(format_index);
ATF_TC_BODY(format_index, tc)
{
	struct nvme_namespace_data ns = { 0 };
	unsigned int i;

	ATF_REQUIRE_EQ(4096, sizeof(ns));
	ATF_REQUIRE_EQ(128, offsetof(struct nvme_namespace_data, lbaf));
	ATF_REQUIRE_EQ(384,
	    offsetof(struct nvme_namespace_data, vendor_specific));
	ns.nlbaf = 63;
	for (i = 0; i < 64; i++) {
		ns.flbas = (i & 15) | ((i >> 4) << 5) | 0x10;
		ns.lbaf[i] = 12U << NVME_NS_DATA_LBAF_LBADS_SHIFT;
		ATF_CHECK_EQ(i, nvme_ns_data_format_index(&ns));
		ATF_CHECK_EQ(4096, nvme_ns_data_sector_size(&ns));
		ns.lbaf[i] = 0;
	}

	/* Legacy devices reserve the upper two index bits. */
	ns.nlbaf = 15;
	ns.flbas = 0x63;
	ns.lbaf[3] = 9U << NVME_NS_DATA_LBAF_LBADS_SHIFT;
	ATF_CHECK_EQ(3, nvme_ns_data_format_index(&ns));
	ATF_CHECK_EQ(512, nvme_ns_data_sector_size(&ns));
	ns.nlbaf = 16;
	ATF_CHECK_EQ(0, nvme_ns_data_sector_size(&ns));
	ns.nlbaf = 64;
	ns.flbas = 3;
	ATF_CHECK_EQ(0, nvme_ns_data_sector_size(&ns));
	ns.nlbaf = 3;
	ns.lbaf[3] = 32U << NVME_NS_DATA_LBAF_LBADS_SHIFT;
	ATF_CHECK_EQ(0, nvme_ns_data_sector_size(&ns));
}

ATF_TC_WITHOUT_HEAD(format_command);
ATF_TC_BODY(format_command, tc)
{
	struct nvme_command cmd = { 0 };
	unsigned int i;

	for (i = 0; i < 64; i++) {
		nvme_admin_format_cmd(&cmd, 7, 2, 1, 3, 1, i);
		ATF_CHECK_EQ(NVME_OPC_FORMAT_NVM, cmd.opc);
		ATF_CHECK_EQ(7, le32toh(cmd.nsid));
		ATF_CHECK_EQ(0x570U | (i & 15) | ((i >> 4) << 12),
		    le32toh(cmd.cdw10));
	}
	nvme_admin_format_cmd(&cmd, 1, 0, 0, 0, 0, 16);
	ATF_CHECK_EQ(0x1000, le32toh(cmd.cdw10));
}

ATF_TP_ADD_TCS(tp)
{

	ATF_TP_ADD_TC(tp, format_index);
	ATF_TP_ADD_TC(tp, format_command);
	return (atf_no_error());
}
