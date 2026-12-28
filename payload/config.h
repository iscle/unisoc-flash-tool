/*
 * SoC-independent build/layout configuration for the download-agent payload.
 *
 * The payload is linked for and runs entirely from on-chip iRAM. It is loaded
 * and executed by the BootROM via the stock Spreadtrum BSL loader protocol
 * (see host tool), exactly the way the vendor FDL1 stage is loaded.
 *
 * Everything that differs between SoCs (iRAM layout, controller bases, PMIC
 * and clock registers) lives in soc/<SOC>/soc.h, pulled in below. Select the
 * target with `make SOC=sc9832e` (default) or `make SOC=ums512`.
 */
#ifndef __DA_CONFIG_H__
#define __DA_CONFIG_H__

/* Per-SoC register facts + iRAM layout (sc9832e / ums512 / ...). The include
 * path for the selected SoC is added by the Makefile (-Isoc/$(SOC)). */
#include "soc.h"

/* ---- Protocol / DMA buffering (SoC-independent) ----------------------- *
 * MAX_CHUNK is the largest data payload the device accepts/returns in one
 * framed message; it is reported to the host in HELLO. 8 KiB = 16 eMMC blocks.
 * A single shared iobuf (see proto.c) holds either an inbound or an outbound
 * payload, never both, so one buffer of this size is enough. This is far above
 * what USB2-HS needs to stay saturated. */
#ifndef DA_MAX_CHUNK
#define DA_MAX_CHUNK        0x2000u      /* 8 KiB = 16 eMMC blocks */
#endif

/* Largest whole frame on the wire: header + da_io_t(12) + MAX_CHUNK + CRC32,
 * rounded up for alignment. Sizes the rx/tx assembly buffers. */
#ifndef DA_MAX_FRAME
#define DA_MAX_FRAME        8256u
#endif

/* Bytes moved per eMMC transfer through the block staging buffer (dmabuf). A
 * SoC may override this in soc/<SOC>/soc.h when its DMA-reachable scratch
 * window constrains the buffer size (sc9832e does). Defaults to one full
 * chunk, i.e. one eMMC transfer per USB frame. */
#ifndef DA_EMMC_STAGE
#define DA_EMMC_STAGE       DA_MAX_CHUNK
#endif

/* iRAM log ring buffer size (power of two). */
#ifndef DA_LOG_SIZE
#define DA_LOG_SIZE         0x1000u      /* 4 KiB */
#endif

#endif /* __DA_CONFIG_H__ */
