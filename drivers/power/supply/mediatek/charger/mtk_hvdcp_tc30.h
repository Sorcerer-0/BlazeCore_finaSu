/* SPDX-License-Identifier: GPL-2.0 */
/*
 * HVDCP2.0 and TC30, rebuilt from the disassembly of the stock X6831 kernel
 * (4.19.191-g5048da07dcbc). Both pull VBUS up through D+/D- levels.
 */
#ifndef __MTK_HVDCP_TC30_H
#define __MTK_HVDCP_TC30_H

#include <linux/mutex.h>
#include <linux/types.h>

struct charger_manager;
struct wakeup_source;

struct mtk_hvdcp {
	struct mutex access_lock;
	struct mutex pmic_sync_lock;
	struct wakeup_source *ws;
	int vbus_org;		/* uV */
	int vchr_target;	/* uV */
	int leave_retry;
	bool is_tc30;
	bool to_check_chr_type;
	bool is_cable_out_occur;
	bool is_connect;
	bool is_enabled;
};

#ifdef CONFIG_MTK_HVDCP20_SUPPORT
void mtk_hv_init(struct charger_manager *info, struct mtk_hvdcp *h, bool tc30);
void mtk_hv_check_charger(struct charger_manager *info, struct mtk_hvdcp *h);
void mtk_hv_start_algorithm(struct charger_manager *info, struct mtk_hvdcp *h);
int mtk_hv_reset_ta_vchr(struct charger_manager *info, struct mtk_hvdcp *h);
int mtk_hv_leave(struct charger_manager *info, struct mtk_hvdcp *h);
bool mtk_hv_is_connect(struct mtk_hvdcp *h);
void mtk_hv_set_charging_current(struct charger_manager *info,
	struct mtk_hvdcp *h, unsigned int *ichg, unsigned int *aicr);
void mtk_hv_set_to_check(struct mtk_hvdcp *h, bool check);
void mtk_hv_set_cable_out(struct mtk_hvdcp *h, bool out);
void mtk_hv_plug_again(struct charger_manager *info);
void mtk_hv_disable(struct charger_manager *info);
#else
static inline void mtk_hv_init(struct charger_manager *i, struct mtk_hvdcp *h,
			       bool t) { }
static inline void mtk_hv_check_charger(struct charger_manager *i,
					struct mtk_hvdcp *h) { }
static inline void mtk_hv_start_algorithm(struct charger_manager *i,
					  struct mtk_hvdcp *h) { }
static inline int mtk_hv_reset_ta_vchr(struct charger_manager *i,
				       struct mtk_hvdcp *h) { return 0; }
static inline int mtk_hv_leave(struct charger_manager *i,
			       struct mtk_hvdcp *h) { return 0; }
static inline bool mtk_hv_is_connect(struct mtk_hvdcp *h) { return false; }
static inline void mtk_hv_set_charging_current(struct charger_manager *i,
	struct mtk_hvdcp *h, unsigned int *ichg, unsigned int *aicr) { }
static inline void mtk_hv_set_to_check(struct mtk_hvdcp *h, bool c) { }
static inline void mtk_hv_set_cable_out(struct mtk_hvdcp *h, bool o) { }
static inline void mtk_hv_plug_again(struct charger_manager *i) { }
static inline void mtk_hv_disable(struct charger_manager *i) { }
#endif
#endif
