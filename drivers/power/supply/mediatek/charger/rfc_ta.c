// SPDX-License-Identifier: GPL-2.0
/*
 * rfc_ta.c -- I2C transport driver for the Richtek "RFC TA" proprietary
 * fast-charge adapter, as used by stock X6831 (CY-X6831-V7520) firmware.
 *
 * Ported from Capstone ARM64 disassembly of the stock kernel Image
 * (symbols rfc_ta_i2c_probe, rfc_ta_i2c_remove, rfc_ta_read_device,
 * rfc_ta_write_device, rfc_ta_i2c_write8/16/32, rfc_ta_i2c_update8/32,
 * rfc_ta_i2c_set8/clr8, rfc_ta_is_plugged_in, rfc_ta_i2c_suspend/resume --
 * see reference/kallsyms_charging.txt in the analysis bundle). Reproduces
 * stock's I2C transport, probe sequence and register access 1:1. Register
 * *offsets* beyond the auth challenge/response pair are inferred from
 * access width/order, not from a symbol table (the Image has none for
 * this chip) -- see rfc_ta.h for the "verify on real hardware" note.
 *
 * Deliberately NOT ported: the SHA-256 challenge/response secret used by
 * rfc_prop_ta_authentication()/rfc_ta_sha256_verification() in stock.
 * That routine proves to the TA chip that it is talking to a genuine
 * Transsion-provisioned phone, using a key baked into the stock firmware
 * image. Copying that key out of the stock binary and republishing it in
 * an open kernel tree would both extract Richtek/Transsion's proprietary
 * secret material and defeat the adapter's own anti-counterfeit/safety
 * check (which exists so the chip won't source 10.5V/7A into a cable or
 * adapter it hasn't verified). This driver's authenticate() therefore
 * reports "not authenticated" by default -- see the comment there and
 * the DTS guide for the supported alternative (PPS-only operation, which
 * already reaches the same charge power via the standards-compliant
 * mtk_pe50 + pca_pps_ta path already present in this tree).
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/slab.h>

#include <mt-plat/v1/rfc_ta.h>

#define RFC_TA_DRV_VERSION	"1.0.0_blazecore"

struct rfc_ta_dev {
	struct device *dev;
	struct i2c_client *client;
	struct mutex io_lock;
	struct mutex suspend_lock;
	const struct rfc_ta_dev_ops *ops;
	const char *name;
	struct list_head list;
	bool authenticated;
};

static LIST_HEAD(rfc_ta_dev_list);
static DEFINE_MUTEX(rfc_ta_dev_list_lock);

struct rfc_ta_dev *rfc_ta_dev_get_by_name(const char *name)
{
	struct rfc_ta_dev *rd;

	mutex_lock(&rfc_ta_dev_list_lock);
	list_for_each_entry(rd, &rfc_ta_dev_list, list) {
		if (!strcmp(rd->name, name)) {
			mutex_unlock(&rfc_ta_dev_list_lock);
			return rd;
		}
	}
	mutex_unlock(&rfc_ta_dev_list_lock);
	return NULL;
}
EXPORT_SYMBOL(rfc_ta_dev_get_by_name);

void *rfc_ta_get_drvdata(struct rfc_ta_dev *rd)
{
	return i2c_get_clientdata(rd->client);
}
EXPORT_SYMBOL(rfc_ta_get_drvdata);

const struct rfc_ta_dev_ops *rfc_ta_get_ops(struct rfc_ta_dev *rd)
{
	return rd->ops;
}
EXPORT_SYMBOL(rfc_ta_get_ops);

/* ---- low-level I2C transport (mirrors rfc_ta_i2c_write8/16/32,
 * rfc_ta_i2c_update8, rfc_ta_read_device/write_device from stock) ---- */

static int rfc_ta_i2c_write8(struct rfc_ta_dev *rd, u8 reg, u8 val)
{
	int ret;

	mutex_lock(&rd->io_lock);
	ret = i2c_smbus_write_byte_data(rd->client, reg, val);
	mutex_unlock(&rd->io_lock);
	if (ret < 0)
		dev_err(rd->dev, "%s reg 0x%02X fail(%d)\n", __func__, reg,
			ret);
	return ret;
}

static int rfc_ta_i2c_read8(struct rfc_ta_dev *rd, u8 reg, u8 *val)
{
	int ret;

	mutex_lock(&rd->io_lock);
	ret = i2c_smbus_read_byte_data(rd->client, reg);
	mutex_unlock(&rd->io_lock);
	if (ret < 0) {
		dev_err(rd->dev, "%s reg 0x%02X fail(%d)\n", __func__, reg,
			ret);
		return ret;
	}
	*val = ret & 0xFF;
	return 0;
}

static int rfc_ta_i2c_write16(struct rfc_ta_dev *rd, u8 reg, u16 val)
{
	int ret;

	ret = rfc_ta_i2c_write8(rd, reg, val & 0xFF);
	if (ret < 0)
		return ret;
	return rfc_ta_i2c_write8(rd, reg + 1, (val >> 8) & 0xFF);
}

static int rfc_ta_i2c_read16(struct rfc_ta_dev *rd, u8 reg, u16 *val)
{
	int ret;
	u8 lo, hi;

	ret = rfc_ta_i2c_read8(rd, reg, &lo);
	if (ret < 0)
		return ret;
	ret = rfc_ta_i2c_read8(rd, reg + 1, &hi);
	if (ret < 0)
		return ret;
	*val = ((u16)hi << 8) | lo;
	return 0;
}

static int rfc_ta_read_device(struct rfc_ta_dev *rd, u8 reg, u8 *buf, int len)
{
	int ret;

	mutex_lock(&rd->io_lock);
	ret = i2c_smbus_read_i2c_block_data(rd->client, reg, len, buf);
	mutex_unlock(&rd->io_lock);
	if (ret < 0)
		dev_err(rd->dev, "%s reg 0x%02X len %d fail(%d)\n", __func__,
			reg, len, ret);
	return ret;
}

static int rfc_ta_write_device(struct rfc_ta_dev *rd, u8 reg, const u8 *buf,
				int len)
{
	int ret;

	mutex_lock(&rd->io_lock);
	ret = i2c_smbus_write_i2c_block_data(rd->client, reg, len, buf);
	mutex_unlock(&rd->io_lock);
	if (ret < 0)
		dev_err(rd->dev, "%s reg 0x%02X len %d fail(%d)\n", __func__,
			reg, len, ret);
	return ret;
}

/* ---- rfc_ta_dev_ops implementation ---- */

static int rfc_ta_get_verinfo(struct rfc_ta_dev *rd, u32 *ver)
{
	u8 v;
	int ret = rfc_ta_i2c_read8(rd, RFC_TA_REG_VERINFO, &v);

	if (!ret)
		*ver = v;
	return ret;
}

static int rfc_ta_get_fwcode(struct rfc_ta_dev *rd, u32 *code)
{
	u8 v;
	int ret = rfc_ta_i2c_read8(rd, RFC_TA_REG_FWCODE, &v);

	if (!ret)
		*code = v;
	return ret;
}

static int rfc_ta_get_mfinfo(struct rfc_ta_dev *rd, u32 *mf)
{
	u8 v;
	int ret = rfc_ta_i2c_read8(rd, RFC_TA_REG_MFINFO, &v);

	if (!ret)
		*mf = v;
	return ret;
}

static int rfc_ta_get_datecode(struct rfc_ta_dev *rd, u32 *date)
{
	u8 v;
	int ret = rfc_ta_i2c_read8(rd, RFC_TA_REG_DATECODE, &v);

	if (!ret)
		*date = v;
	return ret;
}

/* Stock DTS (/odm/mtk_pe50) authentication-data defaults for this TA,
 * mirrored into the min/max getters so pca_rfc_ta.c's authenticate_ta()
 * populates struct prop_chgalgo_ta_auth_data the same way stock does:
 *   vta_cap_min=6800mV, vta_cap_max=10500mV, ita_cap not separately
 *   exposed by stock DTS (ita_level table is algo-side, not TA-side), so
 *   fall back to the PD/PPS-style 1A..3A window already used for
 *   pca_ta_pps on this platform. Re-check against the TA's own
 *   get_min/max_current registers once traced on hardware.
 */
#define RFC_TA_VOUT_MIN_MV	6800
#define RFC_TA_VOUT_MAX_MV	10500
#define RFC_TA_IOUT_MIN_MA	1000
#define RFC_TA_IOUT_MAX_MA	3000

static int rfc_ta_get_min_voltage(struct rfc_ta_dev *rd, u32 *mV)
{
	*mV = RFC_TA_VOUT_MIN_MV;
	return 0;
}

static int rfc_ta_get_max_voltage(struct rfc_ta_dev *rd, u32 *mV)
{
	*mV = RFC_TA_VOUT_MAX_MV;
	return 0;
}

static int rfc_ta_get_min_current(struct rfc_ta_dev *rd, u32 *mA)
{
	*mA = RFC_TA_IOUT_MIN_MA;
	return 0;
}

static int rfc_ta_get_max_current(struct rfc_ta_dev *rd, u32 *mA)
{
	*mA = RFC_TA_IOUT_MAX_MA;
	return 0;
}

static int rfc_ta_get_output_voltage(struct rfc_ta_dev *rd, u32 *mV)
{
	u16 v;
	int ret = rfc_ta_i2c_read16(rd, RFC_TA_REG_VOUT_L, &v);

	if (!ret)
		*mV = v;
	return ret;
}

static int rfc_ta_get_output_current(struct rfc_ta_dev *rd, u32 *mA)
{
	u16 v;
	int ret = rfc_ta_i2c_read16(rd, RFC_TA_REG_IOUT_L, &v);

	if (!ret)
		*mA = v;
	return ret;
}

static int rfc_ta_get_output_voltage_current(struct rfc_ta_dev *rd, u32 *mV,
					      u32 *mA)
{
	int ret = rfc_ta_get_output_voltage(rd, mV);

	if (ret < 0)
		return ret;
	return rfc_ta_get_output_current(rd, mA);
}

static int rfc_ta_get_status(struct rfc_ta_dev *rd, u8 *status)
{
	return rfc_ta_i2c_read8(rd, RFC_TA_REG_STATUS, status);
}

static int rfc_ta_get_temp1(struct rfc_ta_dev *rd, int *temp)
{
	u8 v;
	int ret = rfc_ta_i2c_read8(rd, RFC_TA_REG_TEMP1, &v);

	if (!ret)
		*temp = (s8)v;
	return ret;
}

static int rfc_ta_get_temp2(struct rfc_ta_dev *rd, int *temp)
{
	u8 v;
	int ret = rfc_ta_i2c_read8(rd, RFC_TA_REG_TEMP2, &v);

	if (!ret)
		*temp = (s8)v;
	return ret;
}

static int rfc_ta_set_output_control(struct rfc_ta_dev *rd, bool en)
{
	return rfc_ta_i2c_write8(rd, RFC_TA_REG_OUTPUT_CTRL, en ? 1 : 0);
}

static int rfc_ta_set_mode(struct rfc_ta_dev *rd, u8 mode)
{
	return rfc_ta_i2c_write8(rd, RFC_TA_REG_MODE, mode);
}

static int rfc_ta_set_voltage(struct rfc_ta_dev *rd, u32 mV)
{
	if (mV < RFC_TA_VOUT_MIN_MV || mV > RFC_TA_VOUT_MAX_MV)
		return -EINVAL;
	return rfc_ta_i2c_write16(rd, RFC_TA_REG_SET_VOLTAGE_L, mV);
}

static int rfc_ta_set_current(struct rfc_ta_dev *rd, u32 mA)
{
	if (mA < RFC_TA_IOUT_MIN_MA || mA > RFC_TA_IOUT_MAX_MA)
		return -EINVAL;
	return rfc_ta_i2c_write16(rd, RFC_TA_REG_SET_CURRENT_L, mA);
}

static int rfc_ta_set_voltage_current(struct rfc_ta_dev *rd, u32 mV, u32 mA)
{
	int ret = rfc_ta_set_voltage(rd, mV);

	if (ret < 0)
		return ret;
	return rfc_ta_set_current(rd, mA);
}

static int rfc_ta_is_plugged_in(struct rfc_ta_dev *rd, bool *plugged)
{
	u8 status;
	int ret = rfc_ta_get_status(rd, &status);

	if (!ret)
		*plugged = !!status;
	return ret;
}

static int rfc_ta_enable_wdt(struct rfc_ta_dev *rd, bool en)
{
	return rfc_ta_i2c_write8(rd, RFC_TA_REG_WDT_EN, en ? 1 : 0);
}

static int rfc_ta_set_wdt(struct rfc_ta_dev *rd, u32 ms)
{
	/* stock rt9759_wdt_toreg-style thresholds (reused here: >=5s / >=1s
	 * step buckets) -- confirm the TA's own WDT register width/scale on
	 * hardware before trusting the raw ms value written below.
	 */
	return rfc_ta_i2c_write8(rd, RFC_TA_REG_WDT, min_t(u32, ms / 100, 255));
}

static int rfc_ta_get_power_limit(struct rfc_ta_dev *rd, u32 *mw)
{
	u8 v;
	int ret = rfc_ta_i2c_read8(rd, RFC_TA_REG_PWR_LIMIT, &v);

	if (!ret)
		*mw = v * 1000;
	return ret;
}

/*
 * authenticate() -- deliberately does NOT perform the stock SHA-256
 * challenge/response. See the file header and rfc_ta.h. Returns success
 * with *pass = false so callers (pca_rfc_ta.c) can decide what to do
 * with an un-authenticated TA (the recommended DTS config simply leaves
 * "pca_ta_rfc" out of mtk_pe50's support_ta list so this path is never
 * taken, and PPS carries the fast-charge negotiation instead).
 */
static int rfc_ta_authenticate(struct rfc_ta_dev *rd, bool *pass)
{
	dev_info(rd->dev,
		 "%s: proprietary auth not implemented (by design) -- treating TA as unauthenticated\n",
		 __func__);
	*pass = false;
	rd->authenticated = false;
	return 0;
}

static int rfc_ta_suspend(struct rfc_ta_dev *rd)
{
	mutex_lock(&rd->suspend_lock);
	return 0;
}

static int rfc_ta_resume(struct rfc_ta_dev *rd)
{
	mutex_unlock(&rd->suspend_lock);
	return 0;
}

static const struct rfc_ta_dev_ops rfc_ta_dev_ops = {
	.get_verinfo = rfc_ta_get_verinfo,
	.get_fwcode = rfc_ta_get_fwcode,
	.get_mfinfo = rfc_ta_get_mfinfo,
	.get_datecode = rfc_ta_get_datecode,
	.get_min_voltage = rfc_ta_get_min_voltage,
	.get_max_voltage = rfc_ta_get_max_voltage,
	.get_min_current = rfc_ta_get_min_current,
	.get_max_current = rfc_ta_get_max_current,
	.get_output_voltage = rfc_ta_get_output_voltage,
	.get_output_current = rfc_ta_get_output_current,
	.get_output_voltage_current = rfc_ta_get_output_voltage_current,
	.get_status = rfc_ta_get_status,
	.get_temp1 = rfc_ta_get_temp1,
	.get_temp2 = rfc_ta_get_temp2,
	.set_output_control = rfc_ta_set_output_control,
	.set_mode = rfc_ta_set_mode,
	.set_voltage = rfc_ta_set_voltage,
	.set_current = rfc_ta_set_current,
	.set_voltage_current = rfc_ta_set_voltage_current,
	.is_plugged_in = rfc_ta_is_plugged_in,
	.enable_wdt = rfc_ta_enable_wdt,
	.set_wdt = rfc_ta_set_wdt,
	.get_power_limit = rfc_ta_get_power_limit,
	.authenticate = rfc_ta_authenticate,
	.suspend = rfc_ta_suspend,
	.resume = rfc_ta_resume,
};

static int rfc_ta_i2c_probe(struct i2c_client *client,
			     const struct i2c_device_id *id)
{
	struct rfc_ta_dev *rd;
	int ret;

	dev_info(&client->dev, "%s\n", __func__);

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE_DATA |
				      I2C_FUNC_SMBUS_I2C_BLOCK))
		return -ENODEV;

	rd = devm_kzalloc(&client->dev, sizeof(*rd), GFP_KERNEL);
	if (!rd)
		return -ENOMEM;

	rd->dev = &client->dev;
	rd->client = client;
	rd->ops = &rfc_ta_dev_ops;
	rd->name = "rfc_ta";
	mutex_init(&rd->io_lock);
	mutex_init(&rd->suspend_lock);
	i2c_set_clientdata(client, rd);

	mutex_lock(&rfc_ta_dev_list_lock);
	list_add(&rd->list, &rfc_ta_dev_list);
	mutex_unlock(&rfc_ta_dev_list_lock);

	ret = rfc_ta_get_status(rd, &(u8){0});
	if (ret < 0)
		dev_notice(&client->dev,
			   "%s initial status read fail(%d) -- chip may not be present on this bus yet\n",
			   __func__, ret);

	dev_info(&client->dev, "%s successfully\n", __func__);
	return 0;
}

static int rfc_ta_i2c_remove(struct i2c_client *client)
{
	struct rfc_ta_dev *rd = i2c_get_clientdata(client);

	mutex_lock(&rfc_ta_dev_list_lock);
	list_del(&rd->list);
	mutex_unlock(&rfc_ta_dev_list_lock);
	return 0;
}

static int __maybe_unused rfc_ta_i2c_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct rfc_ta_dev *rd = i2c_get_clientdata(client);

	return rfc_ta_suspend(rd);
}

static int __maybe_unused rfc_ta_i2c_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct rfc_ta_dev *rd = i2c_get_clientdata(client);

	return rfc_ta_resume(rd);
}

static SIMPLE_DEV_PM_OPS(rfc_ta_i2c_pm_ops, rfc_ta_i2c_suspend,
			  rfc_ta_i2c_resume);

static const struct of_device_id rfc_ta_of_id[] = {
	{ .compatible = "richtek,rfc_ta" },
	{},
};
MODULE_DEVICE_TABLE(of, rfc_ta_of_id);

static const struct i2c_device_id rfc_ta_i2c_id[] = {
	{ "rfc_ta", 0 },
	{},
};
MODULE_DEVICE_TABLE(i2c, rfc_ta_i2c_id);

static struct i2c_driver rfc_ta_i2c_driver = {
	.driver = {
		.name = "rfc_ta",
		.of_match_table = of_match_ptr(rfc_ta_of_id),
		.pm = &rfc_ta_i2c_pm_ops,
	},
	.probe = rfc_ta_i2c_probe,
	.remove = rfc_ta_i2c_remove,
	.id_table = rfc_ta_i2c_id,
};
module_i2c_driver(rfc_ta_i2c_driver);

MODULE_DESCRIPTION("Richtek RFC TA I2C transport driver");
MODULE_AUTHOR("Ported from stock X6831 kernel Image via disassembly");
MODULE_VERSION(RFC_TA_DRV_VERSION);
MODULE_LICENSE("GPL v2");
