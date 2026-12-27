// SPDX-License-Identifier: GPL-2.0
/*
 * pca_rfc_ta.c -- prop_chgalgo glue for the Richtek RFC TA adapter.
 *
 * Structured identically to pca_pps_ta.c in this tree (same
 * prop_chgalgo_ta_ops contract, same SIMPLE_PCA_TA_DESC registration
 * pattern), but backed by the I2C rfc_ta device (rfc_ta.c) instead of
 * TCPM/PD. This is what lets pca_dv2_algo.c's support_ta lookup
 * (prop_chgalgo_dev_get_by_name("pca_ta_rfc")) find this TA, matching
 * stock's /odm/mtk_pe50 { support_ta = "pca_ta_pps", "pca_ta_rfc"; }.
 *
 * Ported from Capstone disassembly of stock's pca_rfc_probe/remove/
 * enable_charging/set_cap/get_measure_cap/get_temperature/get_status/
 * is_cc/send_hardreset/authenticate_ta/enable_wdt/set_wdt/get_ta_fw/
 * get_ta_mfinfo symbols.
 */

#include <linux/device.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include <mt-plat/v1/prop_chgalgo_class.h>
#include <mt-plat/v1/rfc_ta.h>

#define PCA_RFC_TA_VERSION	"1.0.0_blazecore"

struct pca_rfc_info {
	struct device *dev;
	struct prop_chgalgo_device *pca;
	struct rfc_ta_dev *rd;
	const struct rfc_ta_dev_ops *rops;
};

static int pca_rfc_enable_charging(struct prop_chgalgo_device *pca, bool en,
				    u32 mV, u32 mA)
{
	struct pca_rfc_info *info = prop_chgalgo_get_drvdata(pca);
	int ret;

	PCA_DBG("en = %d, %dmV, %dmA\n", en, mV, mA);

	if (en) {
		ret = info->rops->set_voltage_current(info->rd, mV, mA);
		if (ret < 0) {
			PCA_ERR("set cap fail(%d)\n", ret);
			return ret;
		}
	}
	ret = info->rops->set_output_control(info->rd, en);
	if (ret < 0)
		PCA_ERR("fail(%d)\n", ret);
	return ret;
}

static int pca_rfc_set_cap(struct prop_chgalgo_device *pca, u32 mV, u32 mA)
{
	struct pca_rfc_info *info = prop_chgalgo_get_drvdata(pca);
	int ret = info->rops->set_voltage_current(info->rd, mV, mA);

	if (ret < 0)
		PCA_ERR("fail(%d)\n", ret);
	else
		PCA_DBG("%dmV, %dmA\n", mV, mA);
	return ret;
}

static int pca_rfc_get_measure_cap(struct prop_chgalgo_device *pca, u32 *mV,
				    u32 *mA)
{
	struct pca_rfc_info *info = prop_chgalgo_get_drvdata(pca);
	int ret = info->rops->get_output_voltage_current(info->rd, mV, mA);

	if (ret < 0)
		PCA_ERR("fail(%d)\n", ret);
	return ret;
}

static int pca_rfc_get_temperature(struct prop_chgalgo_device *pca,
				    int *temp)
{
	struct pca_rfc_info *info = prop_chgalgo_get_drvdata(pca);
	int ret = info->rops->get_temp1(info->rd, temp);

	if (ret < 0)
		PCA_ERR("fail(%d)\n", ret);
	return ret;
}

static int pca_rfc_get_status(struct prop_chgalgo_device *pca,
			       struct prop_chgalgo_ta_status *ta_status)
{
	struct pca_rfc_info *info = prop_chgalgo_get_drvdata(pca);
	u8 status;
	int ret, t1 = 0, t2 = 0;

	ret = info->rops->get_status(info->rd, &status);
	if (ret < 0) {
		PCA_ERR("fail(%d)\n", ret);
		return ret;
	}
	info->rops->get_temp1(info->rd, &t1);
	info->rops->get_temp2(info->rd, &t2);

	memset(ta_status, 0, sizeof(*ta_status));
	ta_status->temp1 = t1;
	ta_status->temp2 = t2;
	ta_status->present_input = !!(status & BIT(0));
	ta_status->present_battery_input = !!(status & BIT(1));
	ta_status->ovp = !!(status & BIT(2));
	ta_status->ocp = !!(status & BIT(3));
	ta_status->otp = !!(status & BIT(4));
	return 0;
}

static int pca_rfc_is_cc(struct prop_chgalgo_device *pca, bool *cc)
{
	/* stock's pca_rfc_is_cc has no 1:1 register readback identified in
	 * the disassembly beyond reusing get_status(); keep behavior
	 * conservative (report "not in CC" so callers fall back to CV
	 * handling) until confirmed on hardware.
	 */
	*cc = false;
	return 0;
}

static int pca_rfc_send_hardreset(struct prop_chgalgo_device *pca)
{
	struct pca_rfc_info *info = prop_chgalgo_get_drvdata(pca);

	return info->rops->set_output_control(info->rd, false);
}

static int pca_rfc_authenticate_ta(struct prop_chgalgo_device *pca,
				    struct prop_chgalgo_ta_auth_data *data)
{
	struct pca_rfc_info *info = prop_chgalgo_get_drvdata(pca);
	bool pass = false;
	u32 vmin, vmax, imin, imax;
	int ret;

	ret = info->rops->authenticate(info->rd, &pass);
	if (ret < 0) {
		PCA_ERR("fail(%d)\n", ret);
		return ret;
	}
	if (!pass) {
		/* See rfc_ta.c authenticate(): this build does not carry the
		 * proprietary secret, so a real RFC TA will never pass here.
		 * Returning -ENODEV makes pca_dv2_algo.c skip this TA and
		 * fall through to pca_ta_pps, which is the supported path.
		 */
		PCA_INFO("rfc_ta not authenticated, use pca_ta_pps instead\n");
		return -ENODEV;
	}

	info->rops->get_min_voltage(info->rd, &vmin);
	info->rops->get_max_voltage(info->rd, &vmax);
	info->rops->get_min_current(info->rd, &imin);
	info->rops->get_max_current(info->rd, &imax);

	memset(data, 0, sizeof(*data));
	data->vta_min = vmin;
	data->vta_max = vmax;
	data->ita_min = imin;
	data->ita_max = imax;
	data->support_meas_cap = true;
	data->support_status = true;
	return 0;
}

static int pca_rfc_enable_wdt(struct prop_chgalgo_device *pca, bool en)
{
	struct pca_rfc_info *info = prop_chgalgo_get_drvdata(pca);

	return info->rops->enable_wdt(info->rd, en);
}

static int pca_rfc_set_wdt(struct prop_chgalgo_device *pca, u32 ms)
{
	struct pca_rfc_info *info = prop_chgalgo_get_drvdata(pca);

	return info->rops->set_wdt(info->rd, ms);
}

static const struct prop_chgalgo_ta_ops pca_rfc_ta_ops = {
	.enable_charging = pca_rfc_enable_charging,
	.set_cap = pca_rfc_set_cap,
	.get_measure_cap = pca_rfc_get_measure_cap,
	.get_temperature = pca_rfc_get_temperature,
	.get_status = pca_rfc_get_status,
	.is_cc = pca_rfc_is_cc,
	.send_hardreset = pca_rfc_send_hardreset,
	.authenticate_ta = pca_rfc_authenticate_ta,
	.enable_wdt = pca_rfc_enable_wdt,
	.set_wdt = pca_rfc_set_wdt,
};

SIMPLE_PCA_TA_DESC(pca_ta_rfc, pca_rfc_ta_ops);

static int pca_rfc_probe(struct platform_device *pdev)
{
	struct pca_rfc_info *info;
	int ret;

	dev_info(&pdev->dev, "%s\n", __func__);

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;
	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);

	info->rd = rfc_ta_dev_get_by_name("rfc_ta");
	if (!info->rd) {
		dev_notice(info->dev, "%s rfc_ta not probed yet, defer\n",
			   __func__);
		return -EPROBE_DEFER;
	}
	info->rops = rfc_ta_get_ops(info->rd);

	info->pca = prop_chgalgo_device_register(info->dev, &pca_ta_rfc_desc,
						  info);
	if (!info->pca) {
		dev_notice(info->dev, "%s register fail\n", __func__);
		return -EINVAL;
	}

	dev_info(info->dev, "%s successfully\n", __func__);
	return 0;
}

static int pca_rfc_remove(struct platform_device *pdev)
{
	return 0;
}

static const struct of_device_id pca_rfc_of_id[] = {
	{ .compatible = "richtek,pca_rfc_ta" },
	{},
};
MODULE_DEVICE_TABLE(of, pca_rfc_of_id);

static struct platform_driver pca_rfc_platdrv = {
	.driver = {
		.name = "pca_rfc_ta",
		.owner = THIS_MODULE,
		.of_match_table = of_match_ptr(pca_rfc_of_id),
	},
	.probe = pca_rfc_probe,
	.remove = pca_rfc_remove,
};
module_platform_driver(pca_rfc_platdrv);

MODULE_DESCRIPTION("Richtek RFC TA For PCA (prop_chgalgo glue)");
MODULE_AUTHOR("Ported from stock X6831 kernel Image via disassembly");
MODULE_VERSION(PCA_RFC_TA_VERSION);
MODULE_LICENSE("GPL v2");
