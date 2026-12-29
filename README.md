# unisoc-flash-tool

A from-scratch, bare-metal **download agent** for Unisoc/Spreadtrum SoCs, plus a
from-scratch **host tool** to drive it. The agent runs entirely from on-chip
iRAM (no DRAM), is injected through the stock Spreadtrum BootROM **BSL loader**,
and then exposes direct raw **eMMC** read/write/erase, GPT partition access, a
self-log and MMIO peek/poke over USB — enough to install a self-built OS onto a
device without the vendor tools.

Everything here is written from scratch from the SoCs' register layouts; no
vendor BSP code is reused.

## Supported SoCs

| SoC | Codename | Marketed | Status |
|-----|----------|----------|--------|
| SC9832E | sharkle | SL8541E | brought up on real hardware — USB + eMMC read/write **verified** |
| UMS512 | sharkl5pro | Tiger T610 / T618 | drivers transcribed from BSP; **not yet hardware-verified** |
| UMS9230 | qogirl6 | Tiger T606 / T612 / T616 | USB bring-up, UFS link-up, and UFS read/write all **verified** on a DOOGEE Note56X Pro (read matches stock backup byte-for-byte; WRITE(10) proven on `reserve1` and restored); device is UFS (no eMMC) |

See the per-capability matrix in [`payload/README.md`](payload/README.md#status--what-is-verified-here-vs-on-hardware)
for exactly what is build-clean vs. exercised on silicon. Verification is
incremental and the tables are updated as each path is confirmed.

The targets share **all** of the payload logic and the entire host tool.
They differ only in a per-SoC register header + bring-up file (`payload/soc/<soc>/`):
both use the same Mentor MUSB USB device controller, the same SDHCI "v40"
(r8p0) eMMC controller and the same SC8800X UART — only the base addresses, the
PMIC (SC2721 vs SC2730), the eMMC clock-gate location (AP-AHB vs AP-APB) and the
ADI bus mode differ.

## Layout

```
unisoc-flash-tool/
├── protocol/            the wire contract shared by payload AND host
│   ├── da_proto.h        framed protocol (magic/seq/opcode/len/CRCs)
│   └── da_crc.h          CRC-16 (header) + CRC-32 (payload)
├── payload/             the bare-metal download agent (AArch64)
│   ├── common/           SoC-independent: boot, usb, emmc, uart, adi, proto, log, main
│   ├── include/          shared headers
│   ├── soc/<soc>/        per-SoC: soc.h (registers), plat.c (bring-up), soc.mk (iRAM map)
│   ├── config.h          protocol/buffer sizes (pulls soc.h)
│   ├── linker.lds.in     iRAM link script (preprocessed)
│   └── Makefile          `make SOC=sc9832e | ums512 | ums9230`
└── host/                C + libusb host tool (`unisoc-dl`)
```

## Quick start

```bash
# 1. build the payload for your SoC
cd payload && make SOC=ums512            # or SOC=sc9832e (default)

# 2. build the host tool
cd ../host && make                       # -> ./unisoc-dl

# 3. put the device in BootROM USB download mode (enumerates as 1782:4d00), then:
./unisoc-dl --soc ums512 autoload ../payload/build/ums512/da.bin -- info
```

See `payload/README.md` and `host/README.md` for details, the protocol, and the
list of what is verified in software vs. what must be confirmed on hardware.

## A serial console

The agent mirrors its iRAM log to **UART1 at 115200 8N1** (the SC8800X serial
block), so a serial terminal shows a live console of bring-up and every command
in addition to the USB `pull-log` snapshot.
