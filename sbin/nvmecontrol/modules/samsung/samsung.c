/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (C) 2022 Wanpeng Qian <wanpengqian@gmail.org>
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
#include <sys/endian.h>
#include <sys/ioccom.h>

#include <stdio.h>

#include "nvmecontrol.h"

struct samsung_log_extended_smart {
	uint8_t		kv[256]; /* Key-Value pair */
	uint32_t	lwaf;	/* Lifetime Write Amplification */
	uint32_t	thwaf;	/* Trailing Hour Write Amplification Factor */
	uint8_t		luw[16]; /* Lifetime User Writes */
	uint8_t		lnw[16]; /* Lifetime NAND Writes */
	uint8_t		lur[16]; /* Lifetime User Reads */
	uint32_t	lrbc;	/* Lifetime Retired Block Count */
	uint16_t	ct;	/* Current Temperature */
	uint16_t	ch;	/* Capacitor Health */
	uint32_t	luurb;	/* Lifetime Unused Reserved Block */
	uint64_t	rrc;	/* Read Reclaim Count */
	uint64_t	lueccc;	/* Lifetime Uncorrectable ECC count */
	uint32_t	lurb;	/* Lifetime Used Reserved Block */
	uint8_t		poh[16]; /* Power on Hours */
	uint8_t		npoc[16]; /* Normal Power Off Count */
	uint8_t		spoc[16]; /* Sudden Power Off Count */
	uint32_t	pi;	/* Performance Indicator */
} __packed;
_Static_assert(sizeof(struct samsung_log_extended_smart) == 396,
    "Invalid Samsung extended SMART layout");

/* Decode packed little-endian counters at full precision even on i386. */
static char *
counter_string(const uint8_t counter[16], char buf[UINT128_DIG + 1])
{
	unsigned int carry;
	int i, j;

	for (j = 0; j < UINT128_DIG; j++)
		buf[j] = '0';
	buf[UINT128_DIG] = '\0';
	for (i = 15; i >= 0; i--) {
		carry = counter[i];
		for (j = UINT128_DIG - 1; j >= 0; j--) {
			carry += (buf[j] - '0') * 256;
			buf[j] = '0' + carry % 10;
			carry /= 10;
		}
	}
	while (*buf == '0' && buf[1] != '\0')
		buf++;
	return (buf);
}

static void
print_samsung_extended_smart(const struct nvme_controller_data *cdata __unused,
    void *buf, uint32_t size)
{
	const struct samsung_log_extended_smart *temp = buf;
	char cbuf[UINT128_DIG + 1];
	const uint8_t *walker;
	unsigned int i;
	const char *name;
	uint64_t raw;
	uint8_t normalized;

	static const struct kv_name kv[] = {
		{ 0xab, "Lifetime Program Fail Count" },
		{ 0xac, "Lifetime Erase Fail Count" },
		{ 0xad, "Lifetime Wear Leveling Count" },
		{ 0xb8, "Lifetime End to End Error Count" },
		{ 0xc7, "Lifetime CRC Error Count" },
		{ 0xe2, "Media Wear %" },
		{ 0xe3, "Host Read %" },
		{ 0xe4, "Workload Timer" },
		{ 0xea, "Lifetime Thermal Throttle Status" },
		{ 0xf4, "Lifetime Phy Pages Written Count" },
		{ 0xf5, "Lifetime Data Units Written" },
	};

	if (size < sizeof(*temp))
		return;
	printf("Extended SMART Information\n");
	printf("==========================\n");
	/*
	 * walker[0] = Key
	 * walker[1,2] = reserved
	 * walker[3] = Normalized Value
	 * walker[4] = reserved
	 * walker[5..10] = Little Endian Raw value
	 * walker[11] = reserved
	 */
	walker = temp->kv;
	for (i = 0; i < 13; i++, walker += 12) {
		name = kv_lookup(kv, nitems(kv), *walker);
		normalized = walker[3];
		raw = le48dec(walker + 5);
		switch (*walker) {
		case 0:
			break;
		case 0xad:
			printf("%2X %-41s: %3d min: %u max: %u ave: %u\n",
			    *walker, name, normalized,
			    le16dec(walker + 5), le16dec(walker + 7),
			    le16dec(walker + 9));
			break;
		case 0xe2:
			printf("%2X %-41s: %3d %.3f%%\n",
			    *walker, name, normalized,
			    raw / 1024.0);
			break;
		case 0xea:
			printf("%2X %-41s: %3d %d%% %u times\n",
			    *walker, name, normalized,
			    walker[5], le32dec(walker + 6));
			break;
		default:
			printf("%2X %-41s: %3d %ju\n",
			    *walker, name, normalized,
			    (uintmax_t)raw);
			break;
		}
	}

	printf("   Lifetime Write Amplification Factor      : %u\n",
	    le32dec(&temp->lwaf));
	printf("   Trailing Hour Write Amplification Factor : %u\n",
	    le32dec(&temp->thwaf));
	printf("   Lifetime User Writes                     : %s\n",
	    counter_string(temp->luw, cbuf));
	printf("   Lifetime NAND Writes                     : %s\n",
	    counter_string(temp->lnw, cbuf));
	printf("   Lifetime User Reads                      : %s\n",
	    counter_string(temp->lur, cbuf));
	printf("   Lifetime Retired Block Count             : %u\n",
	    le32dec(&temp->lrbc));
	printf("   Current Temperature                      : ");
	print_temp(le16dec(&temp->ct));
	printf("   Capacitor Health                         : %u\n",
	    le16dec(&temp->ch));
	printf("   Reserved Erase Block Count               : %u\n",
	    le32dec(&temp->luurb));
	printf("   Read Reclaim Count                       : %ju\n",
	    (uintmax_t)le64dec(&temp->rrc));
	printf("   Lifetime Uncorrectable ECC Count         : %ju\n",
	    (uintmax_t)le64dec(&temp->lueccc));
	printf("   Reallocated Block Count                  : %u\n",
	    le32dec(&temp->lurb));
	printf("   Power on Hours                           : %s\n",
	    counter_string(temp->poh, cbuf));
	printf("   Normal Power Off Count                   : %s\n",
	    counter_string(temp->npoc, cbuf));
	printf("   Sudden Power Off Count                   : %s\n",
	    counter_string(temp->spoc, cbuf));
	printf("   Performance Indicator                    : %u\n",
	    le32dec(&temp->pi));
}

#define SAMSUNG_LOG_EXTEND_SMART 0xca

NVME_LOGPAGE(samsung_extended_smart,
    SAMSUNG_LOG_EXTEND_SMART,		"samsung", "Extended SMART Information",
    print_samsung_extended_smart,	DEFAULT_SIZE);
