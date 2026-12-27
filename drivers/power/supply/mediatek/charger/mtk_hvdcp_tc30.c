// SPDX-License-Identifier: GPL-2.0
/*
 * HVDCP2.0 (9 V) and TC30 (7.5 V) fast charging, following the stock X6831
 * kernel: mtk_hvdcp20_*() and mtk_tc30_*().
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#ifdef CONFIG_MTK_PMIC_CHIP_MT6358
#include <mt6358/mtk_pmic_api.h>
#endif
#include "mtk_charger_intf.h"

#define HV_VBUS_ORG		5000000		/* uV */
#define HVDCP20_VCHR		9000000		/* uV */
#define TC30_VCHR		7500000		/* uV */
#define HV_DELTA		1000000		/* uV */
#define HV_INPUT_CURRENT	2000000		/* uA */
#define HV_EOC_CURRENT		200000		/* uA */
#define HV_LEAVE_RETRY_MAX	2

#define hv_name(h)	((h)->is_tc30 ? "tc30" : "hvdcp20")

static int hv_vbus(void)
{
	return battery_get_vbus() * 1000;
}

static void hv_disable_chg2(struct charger_manager *info)
{
	bool en = false;

	if (!info->chg2_dev)
		return;

	charger_dev_is_chip_enabled(info->chg2_dev, &en);
	if (en) {
		charger_dev_enable(info->chg2_dev, false);
		charger_dev_set_eoc_current(info->chg1_dev, HV_EOC_CURRENT);
	}
}

static void hv_set_ovp(struct charger_manager *info, bool en)
{
	int ret = pmic_enable_hw_vbus_ovp(en);

	if (ret < 0) {
		chr_err("%s: hw ovp %d failed: %d\n", __func__, en, ret);
		return;
	}
	charger_enable_vbus_ovp(info, en);
}

int mtk_hv_reset_ta_vchr(struct charger_manager *info, struct mtk_hvdcp *h)
{
	int ret, i;

	if (h->is_tc30)
		ret = charger_dev_set_tc30_gpio_enable(info->chg1_dev, false);
	else
		ret = charger_dev_set_dp_dm_recover(info->chg1_dev);
	if (ret < 0) {
		chr_err("%s: %s failed: %d\n", __func__, hv_name(h), ret);
		return ret;
	}

	for (i = 0; i < 3; i++) {
		hv_disable_chg2(info);
		if (abs(hv_vbus() - h->vbus_org) <= HV_DELTA) {
			h->is_connect = false;
			break;
		}
	}

	return ret;
}

/* drive D+/D- so that the adapter raises VBUS */
static int __hv_set_ta_vchr(struct charger_manager *info, struct mtk_hvdcp *h)
{
	int ret;

	if (h->is_cable_out_occur)
		return -EIO;

	hv_disable_chg2(info);

	if (h->is_tc30) {
		ret = charger_dev_set_tc30_gpio_enable(info->chg1_dev, true);
	} else {
		ret = charger_dev_set_dp_0_6_v(info->chg1_dev);
		if (ret >= 0)
			ret = charger_dev_set_dp_3_0_v(info->chg1_dev, true);
		if (ret >= 0)
			ret = charger_dev_set_dm_0_6_v(info->chg1_dev);
	}
	if (ret < 0)
		return ret;

	msleep(250);
	return ret;
}

static int hv_set_ta_vchr(struct charger_manager *info, struct mtk_hvdcp *h)
{
	int retry = 0, before, after, ret;

	while (1) {
		before = hv_vbus();
		ret = __hv_set_ta_vchr(info, h);
		after = hv_vbus();
		chr_err("%s: %s try %d, vbus %d -> %d, ret %d\n", __func__,
			hv_name(h), retry, before, after, ret);

		if (ret == 0 && abs(after - h->vchr_target) < HV_DELTA)
			return 0;

		if (h->is_cable_out_occur || retry > 0 ||
		    mt_get_charger_type() == CHARGER_UNKNOWN ||
		    !info->enable_hv_charging)
			return -EIO;
		retry++;
	}
}

static int hv_detect_ta(struct charger_manager *info, struct mtk_hvdcp *h)
{
	int ret;

	ret = pmic_enable_hw_vbus_ovp(false);
	if (ret < 0)
		goto err;
	charger_enable_vbus_ovp(info, false);

	ret = hv_set_ta_vchr(info, h);
	if (ret < 0) {
		h->to_check_chr_type = false;
		goto err;
	}

	h->is_connect = true;
	/* stock clears the cable-out flag of every other algorithm here */
	mtk_pe20_set_is_cable_out_occur(info, false);
	mtk_pe_set_is_cable_out_occur(info, false);
	if (h->is_tc30)
		info->hvdcp20.is_cable_out_occur = false;
	else
		info->tc30.is_cable_out_occur = false;
	chr_info("%s: %s OK\n", __func__, hv_name(h));
	return ret;

err:
	h->is_connect = false;
	mtk_hv_reset_ta_vchr(info, h);
	hv_set_ovp(info, true);
	return ret;
}

static void hv_plugout_reset(struct charger_manager *info, struct mtk_hvdcp *h)
{
	h->is_connect = false;
	h->to_check_chr_type = true;
	h->is_cable_out_occur = false;
	h->leave_retry = 0;
	hv_set_ovp(info, true);
}

int mtk_hv_leave(struct charger_manager *info, struct mtk_hvdcp *h)
{
	int ret;

	if (h->is_tc30 ? !info->enable_tc30 : !info->enable_hvdcp20)
		return 0;

	ret = mtk_hv_reset_ta_vchr(info, h);
	if (ret < 0 || h->is_connect) {
		chr_err("%s: %s failed, is_connect %d, ret %d\n", __func__,
			hv_name(h), h->is_connect, ret);
		return ret;
	}

	hv_set_ovp(info, true);
	return ret;
}

void mtk_hv_check_charger(struct charger_manager *info, struct mtk_hvdcp *h)
{
	int soc;

	if (h->is_tc30 ? !info->enable_tc30 : !info->enable_hvdcp20)
		return;
	if (!h->is_enabled)
		return;

	mutex_lock(&h->access_lock);
	__pm_stay_awake(h->ws);

	if (!h->is_tc30) {
		charger_dev_set_input_current(info->chg1_dev, 1500000);
		charger_dev_set_charging_current(info->chg1_dev, 2000000);
	}

	if (h->is_cable_out_occur)
		hv_plugout_reset(info, h);

	soc = battery_get_soc();
	if (!h->to_check_chr_type ||
	    mt_get_charger_type() != STANDARD_CHARGER ||
	    soc < info->data.ta_start_battery_soc ||
	    soc >= info->data.ta_stop_battery_soc)
		goto out;

	h->is_cable_out_occur = false;
	h->is_connect = false;

	if (mtk_hv_reset_ta_vchr(info, h) < 0)
		goto out;

	if (hv_detect_ta(info, h) < 0) {
		if (!h->is_tc30)
			mtk_hv_reset_ta_vchr(info, h);
		goto out;
	}
	h->to_check_chr_type = false;
out:
	__pm_relax(h->ws);
	mutex_unlock(&h->access_lock);
}

static bool hv_should_leave_on_current(struct charger_manager *info,
				       struct mtk_hvdcp *h)
{
	int ibat = battery_get_bat_current() * 100;	/* uA */
	int thres = h->is_tc30 ? info->data.tc30_ichg_level_threshold :
				 info->data.hvdcp20_ichg_level_threshold;

	return ibat > 0 && ibat < thres &&
	       battery_get_soc() > info->data.ta_stop_battery_soc;
}

/* stock flips the USB LDO trim on every HVDCP2.0 polling cycle */
static void hvdcp20_toggle_vusb(void)
{
#ifdef CONFIG_MTK_PMIC_CHIP_MT6358
	static bool flip;

	mt6358_upmu_set_rg_vusb_vocal(flip ? 4 : 3);
	mt6358_upmu_set_rg_vusb_vosel(flip ? 10 : 0);
	flip = !flip;
#endif
}

void mtk_hv_start_algorithm(struct charger_manager *info, struct mtk_hvdcp *h)
{
	int vbus, ret = 0;

	if (h->is_tc30 ? !info->enable_tc30 : !info->enable_hvdcp20)
		return;

	if (!info->enable_hv_charging) {
		if (h->is_connect)
			mtk_hv_leave(info, h);
		h->to_check_chr_type = true;
		return;
	}
	if (!h->is_enabled)
		return;

	mutex_lock(&h->access_lock);
	__pm_stay_awake(h->ws);
	if (!h->is_connect)
		goto out;

	vbus = hv_vbus();

	/* adapter fell back to 5 V: leave and allow two new detections */
	if (abs(hv_vbus() - h->vbus_org) < HV_DELTA) {
		if (++h->leave_retry <= HV_LEAVE_RETRY_MAX)
			h->to_check_chr_type = true;
		ret = mtk_hv_leave(info, h);
		if (!h->is_tc30)
			goto retune;
	}

	if (ret >= 0 && hv_should_leave_on_current(info, h))
		ret = mtk_hv_leave(info, h);

retune:
	if (ret < 0 || !h->is_connect)
		goto out;

	if (abs(vbus - h->vchr_target) >= HV_DELTA) {
		if (hv_set_ta_vchr(info, h) < 0)
			mtk_hv_leave(info, h);
	}

	if (!h->is_tc30)
		hvdcp20_toggle_vusb();
out:
	__pm_relax(h->ws);
	mutex_unlock(&h->access_lock);
}

bool mtk_hv_is_connect(struct mtk_hvdcp *h)
{
	return !h->is_cable_out_occur && h->is_connect;
}

void mtk_hv_set_charging_current(struct charger_manager *info,
	struct mtk_hvdcp *h, unsigned int *ichg, unsigned int *aicr)
{
	if (!h->is_connect)
		return;

	*aicr = HV_INPUT_CURRENT;
	*ichg = info->data.ta_ac_charger_current;
}

void mtk_hv_set_to_check(struct mtk_hvdcp *h, bool check)
{
	mutex_lock(&h->access_lock);
	h->to_check_chr_type = check;
	mutex_unlock(&h->access_lock);
}

void mtk_hv_set_cable_out(struct mtk_hvdcp *h, bool out)
{
	mutex_lock(&h->pmic_sync_lock);
	h->is_cable_out_occur = out;
	mutex_unlock(&h->pmic_sync_lock);
}

/* charging was stopped and is running again: allow a new detection */
void mtk_hv_plug_again(struct charger_manager *info)
{
	struct mtk_hvdcp *h[] = { &info->hvdcp20, &info->tc30 };
	int i;

	for (i = 0; i < ARRAY_SIZE(h); i++) {
		if (h[i]->is_enabled)
			continue;
		h[i]->is_enabled = true;
		mtk_hv_set_to_check(h[i], true);
	}
}

void mtk_hv_disable(struct charger_manager *info)
{
	if (info->hvdcp20.is_enabled) {
		info->hvdcp20.is_enabled = false;
		if (mtk_hv_is_connect(&info->hvdcp20))
			mtk_hv_reset_ta_vchr(info, &info->hvdcp20);
	}

	if (info->tc30.is_enabled) {
		if (mtk_hv_is_connect(&info->tc30))
			mtk_hv_reset_ta_vchr(info, &info->tc30);
		msleep(250);
		info->tc30.is_enabled = false;
	}
}

void mtk_hv_init(struct charger_manager *info, struct mtk_hvdcp *h, bool tc30)
{
	h->is_tc30 = tc30;
	h->ws = wakeup_source_register(&info->pdev->dev,
		tc30 ? "tc30 suspend wakelock" : "hvdcp20 suspend wakelock");
	mutex_init(&h->access_lock);
	mutex_init(&h->pmic_sync_lock);
	h->vbus_org = HV_VBUS_ORG;
	h->vchr_target = tc30 ? TC30_VCHR : HVDCP20_VCHR;
	h->to_check_chr_type = true;
	h->is_enabled = true;
}
