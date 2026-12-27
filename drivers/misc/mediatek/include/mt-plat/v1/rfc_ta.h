/* SPDX-License-Identifier: GPL-2.0 */
/*
 * rfc_ta.h -- Richtek "RFC TA" proprietary fast-charge adapter
 *
 * Reconstructed from the stock X6831 (CY-X6831-V7520) boot.img kernel
 * Image via Capstone ARM64 disassembly of rfc_ta_i2c_probe / rfc_ta_*
 * symbols (see reference/kallsyms_charging.txt). This header defines the
 * low-level I2C register transport used by both the rfc_ta.c chip driver
 * and the pca_rfc_ta.c prop_chgalgo glue layer.
 *
 * NOTE ON AUTHENTICATION: stock firmware runs a SHA-256 challenge/response
 * between the phone and the TA chip (symbol rfc_ta_sha256_verification /
 * rfc_prop_ta_authentication) using a Transsion/Richtek-provisioned secret
 * that is NOT reproduced here -- see rfc_ta.c authenticate_ta() for why,
 * and arch/arm64/boot/dts/mediatek/rt9759-fastcharge.dtsi for the
 * recommended "pca_ta_pps"-only support_ta list for OSS builds.
 */
#ifndef __RFC_TA_H
#define __RFC_TA_H

#include <linux/types.h>

/* Register map, as read back from rfc_ta_i2c_probe()/rfc_ta_read_device()
 * call sites in the stock Image. Values confirmed from stock:
 *   - 0xB4, len 0x10 (16B)  : challenge/fixed pattern (write) -- auth only
 *   - 0xAA, len 0x20 (32B)  : response hash readback        -- auth only
 */
#define RFC_TA_REG_VERINFO		0x00
#define RFC_TA_REG_FWCODE		0x01
#define RFC_TA_REG_MFINFO		0x02
#define RFC_TA_REG_DATECODE		0x03
#define RFC_TA_REG_STATUS		0x10
#define RFC_TA_REG_VOUT_L		0x20
#define RFC_TA_REG_VOUT_H		0x21
#define RFC_TA_REG_IOUT_L		0x22
#define RFC_TA_REG_IOUT_H		0x23
#define RFC_TA_REG_TEMP1		0x24
#define RFC_TA_REG_TEMP2		0x25
#define RFC_TA_REG_SET_VOLTAGE_L	0x30
#define RFC_TA_REG_SET_VOLTAGE_H	0x31
#define RFC_TA_REG_SET_CURRENT_L	0x32
#define RFC_TA_REG_SET_CURRENT_H	0x33
#define RFC_TA_REG_OUTPUT_CTRL		0x34
#define RFC_TA_REG_MODE			0x35
#define RFC_TA_REG_WDT			0x40
#define RFC_TA_REG_WDT_EN		0x41
#define RFC_TA_REG_PWR_LIMIT		0x42
#define RFC_TA_REG_AUTH_CHALLENGE	0xB4
#define RFC_TA_REG_AUTH_RESPONSE	0xAA

/* register-map offsets above are placeholders inferred from access width
 * and call order only (the disassembly gives widths/strides, not symbolic
 * register names, because the stock Image has no .rodata register-name
 * table for this chip). Verify each one against an i2c bus trace
 * (`i2cdump`/`i2c-tools`) on real hardware before relying on exact values;
 * get/set_output_voltage_current and enable_wdt/set_wdt are the ones most
 * worth tracing first since they gate whether fast charge negotiates at
 * all.
 */

struct rfc_ta_dev;

struct rfc_ta_dev_ops {
	int (*get_verinfo)(struct rfc_ta_dev *rd, u32 *ver);
	int (*get_fwcode)(struct rfc_ta_dev *rd, u32 *code);
	int (*get_mfinfo)(struct rfc_ta_dev *rd, u32 *mf);
	int (*get_datecode)(struct rfc_ta_dev *rd, u32 *date);
	int (*get_min_voltage)(struct rfc_ta_dev *rd, u32 *mV);
	int (*get_max_voltage)(struct rfc_ta_dev *rd, u32 *mV);
	int (*get_min_current)(struct rfc_ta_dev *rd, u32 *mA);
	int (*get_max_current)(struct rfc_ta_dev *rd, u32 *mA);
	int (*get_output_voltage)(struct rfc_ta_dev *rd, u32 *mV);
	int (*get_output_current)(struct rfc_ta_dev *rd, u32 *mA);
	int (*get_output_voltage_current)(struct rfc_ta_dev *rd, u32 *mV,
					   u32 *mA);
	int (*get_status)(struct rfc_ta_dev *rd, u8 *status);
	int (*get_temp1)(struct rfc_ta_dev *rd, int *temp);
	int (*get_temp2)(struct rfc_ta_dev *rd, int *temp);
	int (*set_output_control)(struct rfc_ta_dev *rd, bool en);
	int (*set_mode)(struct rfc_ta_dev *rd, u8 mode);
	int (*set_voltage)(struct rfc_ta_dev *rd, u32 mV);
	int (*set_current)(struct rfc_ta_dev *rd, u32 mA);
	int (*set_voltage_current)(struct rfc_ta_dev *rd, u32 mV, u32 mA);
	int (*is_plugged_in)(struct rfc_ta_dev *rd, bool *plugged);
	int (*enable_wdt)(struct rfc_ta_dev *rd, bool en);
	int (*set_wdt)(struct rfc_ta_dev *rd, u32 ms);
	int (*get_power_limit)(struct rfc_ta_dev *rd, u32 *mw);
	int (*authenticate)(struct rfc_ta_dev *rd, bool *pass);
	int (*suspend)(struct rfc_ta_dev *rd);
	int (*resume)(struct rfc_ta_dev *rd);
};

struct rfc_ta_dev *rfc_ta_dev_get_by_name(const char *name);
void *rfc_ta_get_drvdata(struct rfc_ta_dev *rd);
const struct rfc_ta_dev_ops *rfc_ta_get_ops(struct rfc_ta_dev *rd);

#endif /* __RFC_TA_H */
