// SPDX-License-Identifier: GPL-2.0
/*
 * tran_usb_switch.c -- Transsion USB/I2C bus switch + RFC-adapter
 * presence detector ("5DV2_SWITCH" in stock dmesg), compatible
 * "tran,usb_switch".
 *
 * Ported from Capstone ARM64 disassembly of stock's
 * tran_usb_switch_probe/parse_dt/ctl/ctl_check, dv2_is_rfc_adapter,
 * dcp_reset_rfc, usb_switch_get/set_property, usb_switch_psy_notifier_cb
 * (reference/kallsyms_charging.txt). Two physical pins (named
 * "rfc,scl8_gpio" / "rfc,sda8_gpio" in stock, with pinctrl states
 * dv2_usb_switch_gpio_{low,high}{1,2} and dv2_rfc_scl8/dv2_rfc_sda8) are
 * shared between (a) plain GPIO/BC1.2 D+/D- signalling to the main
 * charger and (b) the I2C8 bus feeding the rfc_ta chip. This driver's
 * job is purely the electrical mux + "is a genuine RFC adapter actually
 * there" presence check -- it is NOT the authentication step (that is
 * rfc_ta.c's authenticate(), which is intentionally not ported; see its
 * header comment).
 *
 * NOT reconstructed byte-for-byte: the GPIO settle delays below use
 * usleep_range() with the same order-of-magnitude stock used
 * (__const_udelay loops around ~4.3ms per burst); exact timing should be
 * confirmed on hardware with a scope/logic analyzer if adapter
 * detection proves flaky.
 *
 * GPIO/pinctrl node names (dv2_usb_switch_gpio_low1/high1/low2/high2,
 * dv2_rfc_scl8, dv2_rfc_sda8, rfc,scl8_gpio, rfc,sda8_gpio) are carried
 * over verbatim from stock's DT property/state names so this driver can
 * bind to a devicetree fragment named the same way stock's was -- but
 * the stock DTB does not ship those nodes in the boot.img captured here
 * (they live in dtbo.img on real hardware), so the actual GPIO numbers
 * are NOT known from this analysis and must come from the target
 * board's own pinctrl/dtbo. Treat the DTS fragment added alongside this
 * driver as a template, not as confirmed hardware values.
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/slab.h>

#include "mtk_charger_intf.h"
#include <mt-plat/v1/charger_class.h>
#include <mt-plat/v1/charger_type.h>

#define TUS_TAG "5DV2_SWITCH:"
#define tus_info(fmt, ...)  pr_info(TUS_TAG fmt, ##__VA_ARGS__)
#define tus_err(fmt, ...)   pr_info(TUS_TAG fmt, ##__VA_ARGS__)

/* settle time for each GPIO toggle burst; stock used ~17 back-to-back
 * ~4.3ms udelay calls (~73ms total) around each transition -- collapsed
 * here into one sleep of the same rough magnitude.
 */
#define TUS_GPIO_SETTLE_US	75000

struct tran_usb_switch_dev {
	struct device *dev;
	struct device_node *np;
	struct pinctrl *pinctrl;
	struct pinctrl_state *gpio_low1;
	struct pinctrl_state *gpio_high1;
	struct pinctrl_state *gpio_low2;
	struct pinctrl_state *gpio_high2;
	struct pinctrl_state *i2c_sda8;	/* dv2_rfc_sda8 */
	struct pinctrl_state *i2c_scl8;	/* dv2_rfc_scl8 */
	int scl8_gpio;
	int sda8_gpio;
	bool is_switch_built_in_ic;
	bool is_switch_built_in_ic_half;
	bool rfc_dcp_ta;
	bool probe_done;
	struct power_supply *usb_switch_psy;
	struct power_supply_desc psy_desc;
	struct power_supply *chg_psy;
	struct notifier_block psy_nb;
};

static struct charger_device *tus_get_main_chg(void)
{
	return get_charger_by_name("primary_divider_chg");
}

/*
 * dv2_is_rfc_adapter() -- electrical presence check: toggle the shared
 * pin(s) through a request/drive/release sequence and read back two
 * samples. Stock's exact boolean (state0 != 0) || (state1 == 0) looks
 * inverted from a naive "pulled low = present" reading; reproduced
 * as-is since it's a hardware-specific electrical signature, not logic
 * we can derive from first principles. Confirm polarity on real
 * hardware with a meter before trusting this for anything other than
 * "don't run full 10.5V/7A into an unconfirmed adapter" (i.e. default
 * to *not* detected on any doubt).
 */
static int dv2_is_rfc_adapter(struct tran_usb_switch_dev *tus)
{
	bool hvdcp_state0 = false, hvdcp_state1 = false;
	int state0 = 0, state1 = 0;
	int ret = 0;

	if (!tus->is_switch_built_in_ic) {
		ret = gpio_request(tus->sda8_gpio, "dcp_detect");
		if (ret < 0) {
			tus_err("%s: sda8_gpio gpio request fail\n", __func__);
			return ret;
		}
		ret = gpio_request(tus->scl8_gpio, "dcp_detect_scl");
		if (ret < 0) {
			tus_err("%s: scl8_gpio gpio request fail\n", __func__);
			gpio_free(tus->sda8_gpio);
			return ret;
		}
	}

	if (tus->is_switch_built_in_ic) {
		charger_dev_set_hvdcp_dpdm(tus_get_main_chg());
	} else {
		gpiod_direction_output_raw(gpio_to_desc(tus->sda8_gpio), 0);
		gpiod_direction_output_raw(gpio_to_desc(tus->scl8_gpio), 0);
	}
	usleep_range(TUS_GPIO_SETTLE_US, TUS_GPIO_SETTLE_US + 5000);

	if (tus->is_switch_built_in_ic) {
		ret = charger_dev_get_hvdcp_dpdm_status(tus_get_main_chg(),
							 &hvdcp_state0);
		state0 = hvdcp_state0;
	} else {
		state0 = gpiod_get_raw_value(gpio_to_desc(tus->sda8_gpio));
	}
	tus_info("%s: scl8_state0(%d)\n", __func__, state0);

	if (tus->is_switch_built_in_ic) {
		charger_dev_set_hvdcp_dpdm(tus_get_main_chg());
	} else {
		gpiod_set_raw_value(gpio_to_desc(tus->scl8_gpio), 1);
	}
	usleep_range(TUS_GPIO_SETTLE_US, TUS_GPIO_SETTLE_US + 5000);

	if (tus->is_switch_built_in_ic) {
		ret = charger_dev_get_hvdcp_dpdm_status(tus_get_main_chg(),
							 &hvdcp_state1);
		state1 = hvdcp_state1;
	} else {
		state1 = gpiod_get_raw_value(gpio_to_desc(tus->sda8_gpio));
	}
	tus_info("%s: scl8_state1(%d)\n", __func__, state1);

	if (!tus->is_switch_built_in_ic) {
		gpio_free(tus->sda8_gpio);
		gpio_free(tus->scl8_gpio);
	}

	return (state0 != 0) || (state1 == 0);
}

static int tran_usb_switch_ctl(struct tran_usb_switch_dev *tus, bool en)
{
	struct charger_device *chg = tus_get_main_chg();
	int ret;

	tus_info("usb_switch_ctl=%d\n", en);

	if (!tus->is_switch_built_in_ic &&
	    (!tus->pinctrl || IS_ERR(tus->pinctrl))) {
		tus_err("switch Cannot find dual pinctrl!\n");
		return -ENODEV;
	}

	if (!en) {
		if (tus->is_switch_built_in_ic)
			charger_dev_set_hvdcp_dpdm(chg);
		else if (!tus->is_switch_built_in_ic_half)
			pinctrl_select_state(tus->pinctrl, tus->gpio_low1);
		if (tus->is_switch_built_in_ic_half)
			pinctrl_select_state(tus->pinctrl, tus->gpio_low2);
		tus->rfc_dcp_ta = false;
		return 0;
	}

	/* enable: drive the "look for an RFC TA" sequence */
	if (tus->is_switch_built_in_ic_half) {
		tus_info("pinctrl_usb_switch_gpio_high1!\n");
		pinctrl_select_state(tus->pinctrl, tus->gpio_high1);
		pinctrl_select_state(tus->pinctrl, tus->gpio_high2);
		charger_dev_set_hvdcp_dpdm(chg);
	} else {
		pinctrl_select_state(tus->pinctrl, tus->gpio_high1);
		pinctrl_select_state(tus->pinctrl, tus->gpio_high2);
	}
	usleep_range(TUS_GPIO_SETTLE_US, TUS_GPIO_SETTLE_US + 5000);

	ret = dv2_is_rfc_adapter(tus);
	tus_info("retry_times = %d, is_rfc_adapter = %d\n", 0, ret);

	if (ret <= 0) {
		/* not a genuine RFC adapter: fall back to normal charging */
		if (tus->is_switch_built_in_ic)
			charger_dev_set_hvdcp_dpdm(chg);
		else {
			pinctrl_select_state(tus->pinctrl, tus->gpio_low1);
			pinctrl_select_state(tus->pinctrl, tus->gpio_low2);
		}
		tus->rfc_dcp_ta = false;
		return 0;
	}

	tus->rfc_dcp_ta = true;
	if (!tus->is_switch_built_in_ic) {
		pinctrl_select_state(tus->pinctrl, tus->i2c_sda8);
		pinctrl_select_state(tus->pinctrl, tus->i2c_scl8);
	}
	tus_info("%s: is rfc_adapter, gpio switch to i2c mode\n", __func__);
	tus_info("rfc_dcp_ta=%d\n", tus->rfc_dcp_ta);
	return 0;
}

static void tran_usb_switch_ctl_check(struct tran_usb_switch_dev *tus,
				       int chr_type, int chg_in)
{
	tus_info("%s:chr_type=%d en=%d rfc_dcp_ta=%d\n", __func__, chr_type,
		 chg_in, tus->rfc_dcp_ta);

	/* stock only probes for the RFC adapter on STANDARD_CHARGER (BC1.2
	 * DCP, numeric 4 in mtk_chg_type_det.c's enum); anything else gets
	 * switched straight back to normal charging.
	 */
	if (chr_type == STANDARD_CHARGER)
		tran_usb_switch_ctl(tus, chg_in != 0);
	else
		tran_usb_switch_ctl(tus, false);
}

static int tran_usb_switch_parse_dt(struct tran_usb_switch_dev *tus)
{
	struct device_node *np = tus->np;

	tus->is_switch_built_in_ic =
		of_property_read_bool(np, "switch_built_in_ic");
	tus->is_switch_built_in_ic_half =
		of_property_read_bool(np, "switch_built_in_ic_half");
	tus_info("%s: is_switch_built_in_ic=%d\n", __func__,
		 tus->is_switch_built_in_ic);

	if (!tus->is_switch_built_in_ic || tus->is_switch_built_in_ic_half) {
		tus->pinctrl = devm_pinctrl_get(tus->dev);
		if (IS_ERR(tus->pinctrl)) {
			tus_err("Cannot find dv2 pinctrl!\n");
			return -ENODEV;
		}

#define LOOKUP(field, name) \
	do { \
		tus->field = pinctrl_lookup_state(tus->pinctrl, name); \
		if (IS_ERR(tus->field)) { \
			tus_err("Cannot find dv2 pinctrl %s\n", name); \
			return PTR_ERR(tus->field); \
		} \
	} while (0)

		LOOKUP(gpio_low1, "dv2_usb_switch_gpio_low1");
		LOOKUP(gpio_high1, "dv2_usb_switch_gpio_high1");
		LOOKUP(gpio_low2, "dv2_usb_switch_gpio_low2");
		LOOKUP(gpio_high2, "dv2_usb_switch_gpio_high2");
#undef LOOKUP
	}

	if (!tus->is_switch_built_in_ic_half) {
		if (!tus->is_switch_built_in_ic) {
			tus->i2c_sda8 = pinctrl_lookup_state(tus->pinctrl,
							      "dv2_rfc_sda8");
			if (IS_ERR(tus->i2c_sda8)) {
				tus_err("Cannot find dv2 pinctrl_dv2_dcp_sda8_pin\n");
				return PTR_ERR(tus->i2c_sda8);
			}
		}
		tus_info("****%s:end Init Drive dv2 adaptor swicth!!\n",
			 "tran_dv2_adaptor_gpio_init");

		if (!tus->is_switch_built_in_ic) {
			tus->scl8_gpio = of_get_named_gpio(tus->np,
							    "rfc,scl8_gpio", 0);
			if (tus->scl8_gpio < 0) {
				tus_err("%s: scl8_gpio get_named fail\n",
					"dcp_detect_parse_dt");
			} else {
				tus->i2c_scl8 = pinctrl_lookup_state(
					tus->pinctrl, "dv2_rfc_scl8");
				if (IS_ERR(tus->i2c_scl8)) {
					tus_err("Cannot find dv2 pinctrl_dv2_dcp_scl8_pin\n");
					return PTR_ERR(tus->i2c_scl8);
				}
				tus_info("****%s:end Init Drive dv2 adaptor!!!!!\n",
					 "tran_dv2_adaptor_gpio_init");
			}

			tus->sda8_gpio = of_get_named_gpio(tus->np,
							    "rfc,sda8_gpio", 0);
			if (tus->sda8_gpio < 0)
				tus_err("%s: sda8_gpio get_named fail\n",
					"dcp_detect_parse_dt");

			tus_info("%s: scl8_gpio/sda8_gpio = %d, %d\n",
				 "dcp_detect_parse_dt", tus->sda8_gpio,
				 tus->scl8_gpio);

			if (tus->i2c_sda8 && tus->i2c_scl8 && !IS_ERR(tus->i2c_sda8)) {
				pinctrl_select_state(tus->pinctrl,
						      tus->i2c_sda8);
				pinctrl_select_state(tus->pinctrl,
						      tus->i2c_scl8);
			}
		}
	}
	return 0;
}

static int usb_switch_get_property(struct power_supply *psy,
				    enum power_supply_property psp,
				    union power_supply_propval *val)
{
	struct tran_usb_switch_dev *tus = power_supply_get_drvdata(psy);

	if (psp != POWER_SUPPLY_PROP_ONLINE)
		return -EINVAL;

	val->intval = tus->rfc_dcp_ta;
	tus_info("%s: rfc_online=%d\n", __func__, val->intval);
	return 0;
}

static int usb_switch_set_property(struct power_supply *psy,
				    enum power_supply_property psp,
				    const union power_supply_propval *val)
{
	struct tran_usb_switch_dev *tus = power_supply_get_drvdata(psy);

	tus_info("%s\n", __func__);
	if (!tus)
		return -ENODEV;
	if (psp != POWER_SUPPLY_PROP_ONLINE)
		return -EINVAL;

	tus->rfc_dcp_ta = !!val->intval;
	tus_info("%s: rfc_online=%d\n", __func__, tus->rfc_dcp_ta);
	return 0;
}

static enum power_supply_property usb_switch_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
};

static int usb_switch_psy_notifier_cb(struct notifier_block *nb,
				       unsigned long event, void *data)
{
	struct tran_usb_switch_dev *tus =
		container_of(nb, struct tran_usb_switch_dev, psy_nb);
	struct power_supply *psy = data;
	union power_supply_propval val;
	int ret;

	tus_info("%s event=%d\n", __func__, (int)event);

	if (!event) {
		tus->chg_psy = power_supply_get_by_name("charger");
		if (!tus->chg_psy)
			tus_err("%s get power supply fail\n", __func__);
		return NOTIFY_OK;
	}

	if (psy != tus->chg_psy)
		return NOTIFY_OK;

	ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_CHARGE_TYPE,
					 &val);
	if (ret) {
		tus_err("%s get psy chr type fail(%d)\n", __func__, ret);
		return NOTIFY_OK;
	}

	tran_usb_switch_ctl_check(tus, val.intval, 1);
	return NOTIFY_OK;
}

static int tran_usb_switch_probe(struct platform_device *pdev)
{
	struct tran_usb_switch_dev *tus;
	int ret;

	tus_info("tran_usb_switch_probe\n");

	tus = devm_kzalloc(&pdev->dev, sizeof(*tus), GFP_KERNEL);
	if (!tus)
		return -ENOMEM;

	tus->dev = &pdev->dev;
	tus->np = pdev->dev.of_node;
	platform_set_drvdata(pdev, tus);

	ret = tran_usb_switch_parse_dt(tus);
	if (ret < 0) {
		tus_err("tran_usb_switch_parse_dt fail\n");
		return ret;
	}

	tus->psy_desc.name = "usb_switch";
	tus->psy_desc.type = POWER_SUPPLY_TYPE_UNKNOWN;
	tus->psy_desc.properties = usb_switch_props;
	tus->psy_desc.num_properties = ARRAY_SIZE(usb_switch_props);
	tus->psy_desc.get_property = usb_switch_get_property;
	tus->psy_desc.set_property = usb_switch_set_property;

	tus->usb_switch_psy = devm_power_supply_register(tus->dev,
							  &tus->psy_desc,
							  &(struct power_supply_config){
								  .drv_data = tus,
							  });
	if (IS_ERR(tus->usb_switch_psy)) {
		tus_err("failed to register usb_switch\n");
		return PTR_ERR(tus->usb_switch_psy);
	}

	tus->psy_nb.notifier_call = usb_switch_psy_notifier_cb;
	ret = power_supply_reg_notifier(&tus->psy_nb);
	if (ret < 0) {
		tus_err("usb_switch_psy_register fail\n");
		return ret;
	}
	tus_info("%s: successfully\n", "usb_switch_psy_register");

	tus->chg_psy = power_supply_get_by_name("charger");
	if (!tus->chg_psy)
		tus_err("%s get power supply fail\n", "usb_switch_get_chg_psy");

	tus->probe_done = true;
	tus_info("tran_usb_switch_probe done\n");
	return 0;
}

static int tran_usb_switch_remove(struct platform_device *pdev)
{
	struct tran_usb_switch_dev *tus = platform_get_drvdata(pdev);

	power_supply_unreg_notifier(&tus->psy_nb);
	return 0;
}

static const struct of_device_id tran_usb_switch_of_id[] = {
	{ .compatible = "tran,usb_switch" },
	{},
};
MODULE_DEVICE_TABLE(of, tran_usb_switch_of_id);

static struct platform_driver tran_usb_switch_driver = {
	.driver = {
		.name = "tran_usb_switch",
		.of_match_table = of_match_ptr(tran_usb_switch_of_id),
	},
	.probe = tran_usb_switch_probe,
	.remove = tran_usb_switch_remove,
};
module_platform_driver(tran_usb_switch_driver);

MODULE_DESCRIPTION("Transsion USB/I2C switch + RFC-adapter presence detect");
MODULE_AUTHOR("Ported from stock X6831 kernel Image via disassembly");
MODULE_LICENSE("GPL v2");
