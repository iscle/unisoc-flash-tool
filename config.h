/*
 * Download Agent build/layout configuration for SC9832E / SL8541E (SharkLE).
 *
 * The payload is linked for and runs entirely from on-chip iRAM. It is loaded
 * and executed by the BootROM via the stock Spreadtrum BSL loader protocol
 * (see host tool), exactly the way the vendor FDL1 stage is loaded.
 */
#ifndef __DA_CONFIG_H__
#define __DA_CONFIG_H__

/*
 * iRAM window: 0x5000_0000 .. 0x5001_0000 (64 KiB), mirrored at low 0x0.
 *
 * The BootROM keeps its own scratch and the saved-LR slot in the low part of
 * iRAM while it hands control over (the stock loader's exec_lr workaround
 * targets 0x4f18, inside the low mirror), so we load the payload above that,
 * matching the stock FDL1_STACK reserve of 0x3000. Usable window is therefore
 * 0x5000_3000 .. 0x5001_0000 = 0xD000 = 52 KiB.
 *
 * NOTE: the exact load address is the one thing the BootROM compatibility
 * check (design step 0) must confirm on the real unit. Override at build time
 * with `make DA_LOAD_ADDRESS=0x...` if it differs.
 */
#ifndef DA_LOAD_ADDRESS
#define DA_LOAD_ADDRESS     0x50003000u
#endif
#ifndef DA_IRAM_END
#define DA_IRAM_END         0x50010000u
#endif

#ifndef DA_STACK_SIZE
#define DA_STACK_SIZE       0x2000u      /* 8 KiB */
#endif

/* Protocol / DMA buffering. MAX_CHUNK is the largest data payload the device
 * accepts/returns in one framed message; it is reported to the host in HELLO.
 * 8 KiB = 16 eMMC blocks; two of them give ping-pong double buffering. This is
 * far above what USB2-HS needs to stay saturated (~a few KiB in flight). */
#define DA_MAX_CHUNK        0x2000u      /* 8 KiB = 16 eMMC blocks */

/* Largest whole frame on the wire: header + da_io_t(12) + MAX_CHUNK + CRC32,
 * rounded up for alignment. Sizes the rx/tx assembly buffers. */
#define DA_MAX_FRAME        8256u

/* iRAM log ring buffer size (power of two). */
#define DA_LOG_SIZE         0x1000u      /* 4 KiB */

/* ---- Hardware base addresses (SharkLE, from the BSP hardware map) ------ */
#define USB_BASE_ADDR       0x20200000u  /* SPRD_USB_OTG_PHYS (Mentor MUSB) */
#define EMMC_BASE_ADDR      0x20600000u  /* SPRD_EMMC_PHYS (SDHCI v40)      */

#endif /* __DA_CONFIG_H__ */
