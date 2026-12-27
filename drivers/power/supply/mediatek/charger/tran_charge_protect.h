/* SPDX-License-Identifier: GPL-2.0 */
/* X6831 stock PCB/USB thermal limits and FFC step charging */
#ifndef __TRAN_CHARGE_PROTECT_H
#define __TRAN_CHARGE_PROTECT_H

#define TRAN_LEVELS	9
#define TRAN_STEPS	5

struct tran_therm {
	int level_def[TRAN_LEVELS];	/* deg C */
	int curlmt[TRAN_LEVELS];	/* mA to subtract, -1 = stop */
	int recovery;
	int state;
	int stopped;
};

struct tran_protect {
	struct tran_therm tpcb;
	struct tran_therm tusb;
	int step_vbat[TRAN_STEPS];	/* mV */
	int step_ibat[TRAN_STEPS];	/* mA */
	int hys[TRAN_STEPS - 1];
};

void tran_protect_init(struct tran_protect *p);
int tran_therm_update(struct tran_therm *t, int temp);
int tran_step_ibat_limit(struct tran_protect *p, int vbat_mv);
int tran_tpcb_read(void);
int tran_swchg_pcb_limit_ua(int cur_ua, int temp_mc, int *max_delta);
#endif
