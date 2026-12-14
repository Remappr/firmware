// Pattern check: no GoF pattern (-) — rejected — three small functions: accumulate bursts, then apply the §7.5.1.1 thresholds.
/*
 * PAW3395 firmware-aided lift cut-off calibration (§7.5.1.1): average SQUAL,
 * RawData_Sum and SQUAL2 over at least 3000 bursts taken while the mouse
 * moves, and swap in the unique-surface VarA / VarB / VarC when the SQUAL
 * ratio and the brightness say so. Integer averages, as the datasheet's
 * Var_*_Avg; 32-bit sums, as its note asks.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/paw3395_proto.h>

/* §7.5.1.1 steps 2 and 4. */
#define DARK_RAWDATA_AVG   48U /* below: Var_Squal_TH = 23, else 30 */
#define SQUAL_TH_DARK      23U
#define SQUAL_TH           30U
#define UNIQUE_RAWDATA_AVG 68U
static const struct remappr_paw3395_lift_cal unique_surface = {0x25U, 0x0CU, 0x2DU};

void remappr_paw3395_aid_add(struct remappr_paw3395_aid *aid,
			     const struct remappr_paw3395_motion *m)
{
	if (!m->moved || m->lifted || !m->has_squal2) {
		return;
	}
	aid->samples++;
	aid->squal += m->squal;
	aid->rawdata_sum += m->rawdata_sum;
	aid->squal2 += m->squal2;
}

bool remappr_paw3395_aid_ready(const struct remappr_paw3395_aid *aid)
{
	return aid->samples >= REMAPPR_PAW3395_AID_SAMPLES;
}

bool remappr_paw3395_aid_apply(const struct remappr_paw3395_aid *aid,
			       struct remappr_paw3395_lift_cal *cal)
{
	if (!remappr_paw3395_aid_ready(aid)) {
		return false;
	}
	const uint32_t squal_avg = aid->squal / aid->samples;
	const uint32_t rawdata_avg = aid->rawdata_sum / aid->samples;
	const uint32_t squal2_avg = aid->squal2 / aid->samples;

	if (squal_avg == 0U) {
		return false; /* no features: no ratio to judge */
	}
	const uint32_t th = rawdata_avg < DARK_RAWDATA_AVG ? SQUAL_TH_DARK : SQUAL_TH;
	const uint32_t ratio = squal2_avg * 100U / squal_avg;

	if (ratio >= th || rawdata_avg >= UNIQUE_RAWDATA_AVG) {
		return false;
	}
	*cal = unique_surface;
	return true;
}
