/*
 * Download-agent payload entry (Unisoc/Spreadtrum, SoC selected at build time).
 *
 * Runs from on-chip iRAM, no DRAM. Boot brings up ONLY the bare minimum:
 *   1. log ring              (so every later step is traceable via DUMP_LOG)
 *   2. USB device            (soft-connect; the host enumerates us)
 *   3. protocol dispatch loop (never returns)
 *
 * Everything else -- the platform (ADI/PMIC/eMMC clocks) and the eMMC card --
 * is brought up on demand via DA_OP_INIT commands, never at boot. That way a
 * hang or fault while probing one peripheral is isolated to its own command:
 * the DA still enumerates, PING/DUMP_LOG/READ_REG keep working, and the host
 * can see exactly which init stalled. eMMC commands NAK until DA_INIT_EMMC ran.
 */
#include "common.h"
#include "config.h"
#include "log.h"
#include "usb.h"
#include "proto.h"
#include "cache.h"

int main(void)
{
	log_init();
	LOG("=== unisoc download agent [%s], load=%p ===\n",
	    SOC_NAME, (void *)(uintptr_t)DA_LOAD_ADDRESS);
	LOG("timer: cntfrq=%u Hz (delays use arch timer)\n", arch_timer_hz());

	/* Turn on the MMU + D-cache so the per-byte read/write path runs cached.
	 * All MMIO is mapped Device, so the on-demand peripheral bring-up below is
	 * unaffected; DMA buffers get explicit cache maintenance at hand-off. */
	mmu_enable();

	if (usb_init() != SUCCESS)
		LOG("main: usb_init failed\n");

	proto_init();
	proto_run();            /* never returns */

	return 0;
}
