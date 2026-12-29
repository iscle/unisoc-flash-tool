/*
 * Platform (SoC + PMIC) bring-up API used by the payload.
 *
 * The register *facts* for each SoC live in soc/<SOC>/soc.h; the bring-up
 * *sequence* lives in soc/<SOC>/plat.c (it differs per SoC: SC9832E has eMMC
 * on AP-AHB with an SC2721 PMIC; UMS512 has eMMC on AP-APB with an SC2730 PMIC
 * and a 15-bit ADI bus). This header is the common interface both implement.
 */
#ifndef __PLAT_H__
#define __PLAT_H__

#include "common.h"
#include "config.h"      /* soc.h: register addresses used by the prototypes */

/* ADI primitives (16-bit PMIC registers over the ADI SPI bus). */
void     adi_init(void);
int      adi_read(uintptr_t ana_reg);                 /* <0 on error */
void     adi_write(uintptr_t ana_reg, uint16_t val);
void     adi_setclr(uintptr_t ana_reg, uint16_t set, uint16_t clr);

/* One-shot bring-up performed by the payload (no DRAM). Enables the ADI bus,
 * the eMMC core LDO, the eMMC controller gate + clock source, and resets the
 * eMMC controller. Idempotent / defensive: safe even though the BootROM has
 * already brought up the PLLs and (usually) the PMIC before we run. */
void     plat_bringup(void);

/* Force the USB2 UTMI PHY into a high-speed-ready state (power on, out of
 * reset/suspend/isolation, 16-bit UTMI databus, HS reference clock selected)
 * so the MUSB HS chirp succeeds regardless of what the BootROM left behind.
 * Called by usb_init() before soft-connect. Per-SoC implementation. */
void     usb_phy_init(void);

/* Bring up the UFS M-PHY: enable the controller/analog clocks and the M-PHY
 * supply rails, replay the vendor M-PHY register sequence and pulse the UFS
 * controller reset, leaving the controller ready for HCE. Called once at the
 * top of ufs_init() (mirrors usb_phy_init). Defined only by SoCs that have a
 * UFS controller; others do not reference it. */
void     ufs_phy_init(void);

#endif /* __PLAT_H__ */
