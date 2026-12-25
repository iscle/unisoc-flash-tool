/*
 * Download-agent payload entry (Unisoc/Spreadtrum, SoC selected at build time).
 *
 * Runs from on-chip iRAM, no DRAM. Order of bring-up:
 *   1. log ring              (so every later step is traceable via DUMP_LOG)
 *   2. USB device            (soft-connect; the host enumerates us)
 *   3. platform (ADI/PMIC/eMMC clocks, no DRAM)
 *   4. eMMC controller + card
 *   5. protocol dispatch loop (never returns)
 *
 * A failure in platform/eMMC bring-up is NOT fatal: USB still comes up and the
 * dispatch loop still runs so the host can PING, DUMP_LOG and use READ_REG to
 * debug. eMMC commands then NAK with NOT_READY.
 */
#include "common.h"
#include "config.h"
#include "log.h"
#include "usb.h"
#include "plat.h"
#include "emmc.h"
#include "proto.h"

int main(void)
{
	log_init();
	LOG("=== unisoc download agent [%s], load=%p ===\n",
	    SOC_NAME, (void *)(uintptr_t)DA_LOAD_ADDRESS);

	if (usb_init() != SUCCESS)
		LOG("main: usb_init failed\n");

	plat_bringup();

	if (emmc_init() != SUCCESS)
		LOG("main: emmc_init failed (USB/debug still available)\n");

	proto_init();
	proto_run();            /* never returns */

	return 0;
}
