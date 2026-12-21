/*-
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _POWER_APST_H_
#define _POWER_APST_H_

#define APST_STATES	32
#define APST_MAX_IDLE	0xffffffU

static inline uint64_t
apst_entry(uint32_t target, uint32_t idle)
{

	return (htole64((uint64_t)idle << 8 | target << 3));
}

static inline bool
apst_non_operational(const struct nvme_power_state *state)
{

	return (NVMEV(NVME_PWR_ST_NOPS, state->mps_nops) != 0);
}

/* The caller has checked NPSS and zeroed all unused entries. */
static inline void
apst_generate(const struct nvme_controller_data *cd, uint64_t *data,
    uint32_t limit)
{
	const struct nvme_power_state *state;
	uint64_t latency, idle, next;
	unsigned int i;

	next = 0;
	for (i = cd->npss; i > 0; i--) {
		state = &cd->power_state[i];
		latency = (uint64_t)state->enlat + state->exlat;
		if (apst_non_operational(state) &&
		    latency <= (uint64_t)limit * 1000) {
			/* Wait 50x the latency, rounding up to a nonzero ms. */
			idle = howmany(latency * 50, 1000);
			next = apst_entry(i, MIN(MAX(idle, 1), APST_MAX_IDLE));
		}
		data[i - 1] = next;
	}
}

#endif
