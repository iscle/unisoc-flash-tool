# Download-agent payload (bare-metal AArch64)

A from-scratch bare-metal download-agent (DA) payload for Unisoc/Spreadtrum
SoCs. It runs from on-chip iRAM (no DRAM) and exposes direct raw eMMC
read/write/erase, GPT partition access, a self-log (also mirrored to UART) and
MMIO peek/poke over USB, for installing a user-built OS onto the device.

Two targets are supported and share all of the code below — they differ only in
`soc/<soc>/`:

| `SOC=` | SoC | Codename | USB base | eMMC base | PMIC | eMMC gate | ADI |
|--------|-----|----------|----------|-----------|------|-----------|-----|
| `sc9832e` | SC9832E / SL8541E | sharkle | 0x20200000 | 0x20600000 | SC2721 | AP-AHB | normal |
| `ums512`  | UMS512 (T610/T618) | sharkl5pro | 0x5FFF0000 | 0x71400000 | SC2730 | AP-APB | 15-bit |

```
payload/
├── config.h            protocol/buffer sizes; pulls in soc/<soc>/soc.h
├── linker.lds.in       iRAM link script (preprocessed by the Makefile)
├── Makefile            `make SOC=<soc>` (default sc9832e)
├── include/            shared headers (types, common, log, uart, plat, emmc, usb, proto)
├── common/             SoC-INDEPENDENT drivers + logic
│   ├── boot.S           EL-agnostic AArch64 entry, iRAM stack, BSS clear
│   ├── adi.c            ADI (SPI-to-PMIC) read/write primitives
│   ├── log.c            iRAM ring-buffer log, mirrored to UART
│   ├── uart.c           SC8800X polled serial console (115200 8N1)
│   ├── emmc.c           SDHCI-v40 / SDMA driver (read/write/erase/partition)
│   ├── usb.c            MUSB HS bulk device + Spreadtrum DMA linklist
│   ├── proto.c          framing, CRC, recovery state machine, dispatch
│   └── main.c           bring-up + dispatch loop
└── soc/
    ├── sc9832e/{soc.h,plat.c,soc.mk}   sharkle registers + bring-up + iRAM map
    └── ums512/{soc.h,plat.c,soc.mk}    sharkl5pro registers + bring-up + iRAM map
```

The shared wire-protocol + CRC headers live one level up in `../protocol`
(`da_proto.h`, `da_crc.h`) — the exact same headers the host tool compiles, so
the two ends can never drift.

## What it does (design highlights)

- **No DRAM.** The payload never initialises or uses LPDDR. Everything lives in
  the iRAM window; the tool is USB-bound (~40 MB/s, USB2-HS) and eMMC SDMA keeps
  the pipe fed. Current footprint ≈ 49 KiB of the 52 KiB usable iRAM budget
  (load `0x50003000`, ceiling `0x50010000`), identical on both SoCs; the
  downloaded image is ≈ 13 KiB.
- **High-speed USB, forced.** `usb_init()` calls a per-SoC `usb_phy_init()` that
  drives the USB2 UTMI PHY into a high-speed-ready state (16-bit UTMI databus,
  PORN high, RESET deasserted, SUSPENDM driven, isolation off, functional clock
  selected) before soft-connect, so the MUSB HS chirp succeeds regardless of the
  speed the BootROM left. If HS still cannot be negotiated the stack adapts to
  full-speed automatically (inverted `enum_speed`, descriptors patched to 64 B)
  — correctness is never at stake, only throughput.
- **EL-agnostic boot.** `boot.S` reads `CurrentEL` and sets up VBAR/FP/counter
  for EL3/EL2/EL1; the stack stays in iRAM (never the stock DDR stack).
- **Always recoverable without reset.** Every command is stateless and
  absolutely addressed (`{partition, lba, count}`). Any malformed / truncated /
  bad-CRC / unexpected frame flushes the OUT endpoint, emits a typed NAK and
  returns to idle. All receive waits are timeout-bounded; a MAGIC rescan
  re-aligns a desynced byte stream.
- **Self-logging + serial console.** A 4 KiB iRAM ring captures every init step
  and error; fetch it any time (even after a failure) with `pull-log`
  (DUMP_LOG), and watch it live on UART1 (115200 8N1).

## Building

Needs an AArch64 cross toolchain (`aarch64-linux-gnu-` or `aarch64-none-elf-`).
On Fedora: `dnf install gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu`.

```bash
make                              # SOC=sc9832e  -> build/sc9832e/da.bin
make SOC=ums512                   #              -> build/ums512/da.bin
make SOC=ums512 DA_IRAM_END=0x... # override the iRAM ceiling for a unit
make clean                        # current SOC   /   make clean-all
```

The Makefile compiles with gcc but **links with `ld` directly** (no C runtime /
collect2), the robust pattern for a freestanding image. The iRAM numbers come
from `soc/<soc>/soc.mk` (single source of truth, fed to both the compiler and
the linker-script preprocessor).

## Running

1. Put the device in BootROM USB download mode (it enumerates as `1782:4d00`).
2. `../host/unisoc-dl --soc <soc> load build/<soc>/da.bin` — uploads the payload
   into iRAM via the stock BSL loader handshake and executes it.
3. `../host/unisoc-dl --soc <soc> info|gpt|read|write|flash|dump|erase|pull-log|...`

Or in one shot: `../host/unisoc-dl --soc ums512 autoload build/ums512/da.bin -- info`.

## Protocol opcodes

`HELLO READ WRITE ERASE DUMP_LOG PING RESYNC READ_REG WRITE_REG RESET`
(see `../protocol/da_proto.h`). READ/WRITE/ERASE operate on ≤ `DA_MAX_CHUNK`
(8 KiB = 16 blocks) per frame; the host splits larger transfers.

## Status / what is verified here vs. on hardware

Built clean (`-Wall -Wextra -Werror`) for AArch64 on **both** SoCs. The protocol
engine was verified by a **host-side loopback** of the real `common/proto.c`
against mock USB/eMMC/log (HELLO/READ/WRITE byte-exact; NAK on bad
CRC/opcode/oversize), and the host↔device wire format by shared-header
CRC/struct round-trips and a BSL framing round-trip.

The register-level drivers (MUSB, SDHCI-v40/SDMA, ADI/PMIC/clock + USB-PHY
bring-up) are transcribed from the vendor BSP's register layouts and
**cannot be validated without the target hardware**. Points to confirm on a unit:

- the iRAM ceiling (`DA_IRAM_END`) — both SoCs assume a 64 KiB iRAM at
  `0x50000000`; the SC9832E value is the design's estimate and the UMS512 value
  is carried over from it (T610/T618 iRAM is ≥ 64 KiB in practice);
- that the BootROM accepts an unsigned payload (else the host `--exec-lr` secure
  path is needed; the UMS512 exec-LR slot is unconfirmed);
- the USB-PHY `usb_phy_init()` writes — they are the HS-ready *state* the PHY
  should already hold (the BSP leaves the analog sequence to the BootROM), so
  they are idempotent; the risky PHY soft-reset toggle is gated off behind
  `DA_USB_PHY_HARD_RESET` and should only be enabled if a unit will not come up
  in HS otherwise.

The payload is deliberately resilient: if platform/eMMC bring-up fails, USB
still comes up and the dispatch loop still runs, so `ping`, `pull-log` and
`read-reg`/`write-reg` are available for bring-up debugging (and the UART shows
the log live).
