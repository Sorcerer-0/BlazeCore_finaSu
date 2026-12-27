// SPDX-License-Identifier: GPL-2.0
/*
 * Reconstructed from the stock X6831 4.19.191 Image
 * (__dv2_check_thermal_level, __dv2_algo_cc_cv,
 *  change_current_by_pcb_temp / change_current_by_temp).
 */
#include <linux/kernel.h>
#include <linux/string.h>
#include <mt-plat/mtk_thermal_monitor.h>
#include <mach/mtk_thermal.h>
#include "tran_charge_protect.h"

#define TRAN_STEP_HYS_MV	50
#define TRAN_STATE_NORMAL	4
#define TRAN_STATE_MAX		7

/* stock DT values */
static const struct tran_therm tpcb_stock = {
	.level_def = { 0, 0, 0, 0, 25, 41, 42, 43, 47 },
	.curlmt    = { 0, 0, 0, 0, 0, 500, 1000, 1500, -1 },
	.recovery  = 3,
	.state     = TRAN_STATE_NORMAL,
};

static const struct tran_therm tusb_stock = {
	.level_def = { 0, 0, 0, 0, 25, 65, 70, 80, 90 },
	.curlmt    = { 0, 0, 0, 0, 0, 0, 0, 0, -1 },
	.recovery  = 3,
	.state     = TRAN_STATE_NORMAL,
};

/*
 * Effective stock step table. The stock DT lists only 3 values in
 * dv2_ffc_vbat/ibat but the driver asks for 5, so the read fails and
 * these built-in defaults are used.
 */
static const int step_vbat_stock[TRAN_STEPS] = { 4200, 4400, 4450, 0, 0 };
static const int step_ibat_stock[TRAN_STEPS] = { 3250, 2650, 1750, 1750, 1750 };

void tran_protect_init(struct tran_protect *p)
{
	memset(p, 0, sizeof(*p));
	p->tpcb = tpcb_stock;
	p->tusb = tusb_stock;
	memcpy(p->step_vbat, step_vbat_stock, sizeof(p->step_vbat));
	memcpy(p->step_ibat, step_ibat_stock, sizeof(p->step_ibat));
}

/* returns mA to subtract from the charge current, or -1 to stop */
int tran_therm_update(struct tran_therm *t, int temp)
{
	int s = t->state;
	int top = t->level_def[TRAN_LEVELS - 1];

	/* resume margin after a stop: our choice, not decoded from stock */
	if (t->stopped && temp > top - t->recovery)
		return -1;
	t->stopped = 0;
	if (temp >= top && t->curlmt[TRAN_LEVELS - 1]) {
		t->stopped = 1;
		return -1;
	}

	if (s < TRAN_STATE_NORMAL) {
		if (temp >= t->level_def[s] + t->recovery)
			s++;
		else if (s > 1 && temp <= t->level_def[s - 1] &&
			 t->curlmt[s - 1] > 0)
			s--;
	} else if (s == TRAN_STATE_NORMAL) {
		if (temp >= t->level_def[5] && t->curlmt[5] > 0)
			s = 5;
		else if (temp <= t->level_def[3] && t->curlmt[3] > 0)
			s = 3;
	} else {
		if (temp <= t->level_def[s] - t->recovery)
			s--;
		else if (s < TRAN_STATE_MAX && temp >= t->level_def[s + 1] &&
			 t->curlmt[s + 1] > 0)
			s++;
	}
	t->state = s;
	return t->curlmt[s];
}

/* battery current ceiling in mA for the present battery voltage */
int tran_step_ibat_limit(struct tran_protect *p, int vbat_mv)
{
	int k;

	for (k = 0; k < TRAN_STEPS - 1; k++)
		if (vbat_mv <= p->step_vbat[k] - p->hys[k])
			break;

	/* 50 mV hysteresis against dropping back to the previous step */
	if (k > 0)
		p->hys[k - 1] = TRAN_STEP_HYS_MV;
	if (k < TRAN_STEPS - 1)
		p->hys[k] = 0;
	return p->step_ibat[k];
}

/* PCB temperature in deg C; stock uses thermal sensor 9 (AP/board NTC) */
int tran_tpcb_read(void)
{
	int t = mtk_thermal_get_temp(MTK_THERMAL_SENSOR_AP);

	return t == -127000 ? 25 : t / 1000;
}

/*
 * Switching-charger PCB limiter. Stock code has it, but the stock DT has
 * no "enable_pcb_tml", so stock X6831 does NOT run it. Do not call it if
 * you want stock behaviour. max_delta: set to 0 on every plug-in.
 */
int tran_swchg_pcb_limit_ua(int cur_ua, int temp_mc, int *max_delta)
{
	const int start_mc = 43000, ua_per_mc = 200, min_ua = 1000000;
	int delta = 0;

	if (temp_mc != -127000 && temp_mc > start_mc)
		delta = ua_per_mc * (temp_mc - start_mc);
	*max_delta = max(*max_delta, delta);
	if (*max_delta >= cur_ua)
		*max_delta = cur_ua - min_ua;
	else if (*max_delta < 1)
		*max_delta = 0;
	return max(cur_ua - *max_delta, min_ua);
}
