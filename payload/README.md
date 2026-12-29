# Download-agent payload (bare-metal AArch64)

A from-scratch bare-metal download-agent (DA) payload for Unisoc/Spreadtrum
SoCs. It runs from on-chip iRAM (no DRAM) and exposes direct raw eMMC
read/write/erase, GPT partition access, a self-log (also mirrored to UART) and
MMIO peek/poke over USB, for installing a user-built OS onto the device.

Three targets are supported and share all of the code below — they differ only in
`soc/<soc>/`:

| `SOC=` | SoC | Codename | USB base | eMMC base | PMIC | eMMC gate | ADI |
|--------|-----|----------|----------|-----------|------|-----------|-----|
| `sc9832e` | SC9832E / SL8541E | sharkle | 0x20200000 | 0x20600000 | SC2721 | AP-AHB | normal |
| `ums512`  | UMS512 (T610/T618) | sharkl5pro | 0x5FFF0000 | 0x71400000 | SC2730 | AP-APB | 15-bit |
| `ums9230` | UMS9230 (T606/T612/T616) | qogirl6 | 0x64900000 | 0x201D0000 | SC2730 | AP-APB | 15-bit |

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
    ├── ums512/{soc.h,plat.c,soc.mk}    sharkl5pro registers + bring-up + iRAM map
    └── ums9230/{soc.h,plat.c,soc.mk}   qogirl6 registers + bring-up + iRAM map
```

The shared wire-protocol + CRC headers live one level up in `../protocol`
(`da_proto.h`, `da_crc.h`) — the exact same headers the host tool compiles, so
the two ends can never drift.

## What it does (design highlights)

- **No DRAM.** The payload never initialises or uses LPDDR. Everything lives in
  the iRAM window. The downloaded image is ≈ 16 KiB; with the shared 8 KiB frame
  buffer, eMMC staging buffer, stack and MMU page tables it fits the iRAM budget
  on every target (sc9832e loads at `0x5000`, ceiling `0x10000`; the sharkl5pro
  family at `0x50003000`). On real SC9832E hardware, enabling the iRAM D-cache
  lifts eMMC reads to ≈ 10 MB/s (now eMMC-bound) and writes to ≈ 4.6 MB/s.
- **High-speed USB, forced.** `usb_init()` calls a per-SoC `usb_phy_init()` that
  drives the USB2 UTMI PHY into a high-speed-ready state (3.3 V supply and
  reference clocks on, isolation off, power switches on, VBUS-valid forced, the
  SoC's UTMI width selected, then a PHY soft reset) before soft-connect, so the MUSB HS chirp succeeds regardless of the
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

`HELLO READ WRITE ERASE DUMP_LOG PING RESYNC READ_REG WRITE_REG RESET INIT`
(see `../protocol/da_proto.h`). READ/WRITE/ERASE operate on ≤ `DA_MAX_CHUNK`
(8 KiB = 16 blocks) per frame; the host splits larger transfers.

## Status / what is verified here vs. on hardware

Verification is incremental and per-capability. This matrix reflects what has
actually been exercised on real silicon so far; it is updated as each path is
confirmed.

| `SOC=`    | Build | USB DA enumerate | eMMC R/W | UFS link-up | UFS R/W |
|-----------|-------|------------------|----------|-------------|---------|
| `sc9832e` | ✅    | ✅               | ✅       | n/a         | n/a     |
| `ums512`  | 🔧    | ⚠️               | ⚠️       | n/a         | n/a     |
| `ums9230` | ✅    | ✅               | ⚠️ ¹     | ✅          | ✅ ²    |

Legend: ✅ verified on real hardware · 🔧 builds clean, not hardware-tested (or
exercised but not yet working) · ⚠️ untested / unknown · n/a not present on this
SoC (no UFS controller on sc9832e/ums512 — no `UFS_BASE_ADDR`).

¹ The ums9230 reference unit (DOOGEE Note56X Pro) is a **UFS** device; its SDHCI
  bus is empty, so the eMMC driver cannot be exercised there and is carried
  UNVERIFIED-ON-HARDWARE.
² UFS read/write is **hardware-verified** on the DOOGEE Note56X Pro. `init ufs`
  brings up the link, drains the power-on UNIT ATTENTION via REQUEST SENSE, and
  reports LU0 = 4096 B x 31,240,192 (~122 GiB). Reads match the stock backup
  byte-for-byte (SHA-256 over the static `logo` and `reserve1` partitions, 16 MiB
  total) and are deterministic; WRITE(10) was proven by flashing a modified block
  to `reserve1`, reading the change back, then restoring the original byte-for-byte.
  Descriptors live in an uncached (Normal Non-Cacheable) iRAM window; the bulk
  SCSI data bounce is a write-back-cached slice carved inside that window (with
  explicit cache maintenance) for a fast CPU copy. The link is raised to HS-G3
  (2 lanes, rate B) after device init -- capability-gated and best-effort, with a
  full re-init back to the proven low-speed gear if the switch is left uncertain.
  Read + write are hardware-verified at HS-G3 with the cached bounce; large dumps
  run at ~11 MB/s (SHA-256 byte-identical to the stock backup).

What is behind the ✅ cells:

- **sc9832e** was brought up on a real SC9832E end to end: the agent enumerates
  over USB and the eMMC read/write path works (the "SDMA reaches only low iRAM"
  quirk is an empirical hardware finding, and enabling the iRAM D-cache lifts
  reads to ≈ 10 MB/s / writes ≈ 4.6 MB/s).
- **ums9230** USB bring-up is hardware-verified on the DOOGEE Note56X Pro: the
  agent loads at `0x65000800` via the host `--exec-lr` secure path, re-enumerates,
  and the framed protocol works bidirectionally. UFS **link-up** is likewise
  hardware-verified (the M-PHY replay + `DME_LINKSTARTUP` reach `HCS=0x0000000f`
  — device present, both lists ready, UIC ready), and the full UFS read/write
  path above the link is hardware-verified (see note ²).
- **ums512** is build-clean only — nothing has been exercised on a T610/T618 yet;
  its iRAM ceiling and exec-LR slot (see `soc/ums512/soc.h`) are both unconfirmed.

Independently of hardware, the protocol engine was verified by a **host-side
loopback** of the real `common/proto.c` against mock USB/eMMC/log (HELLO/READ/
WRITE byte-exact; NAK on bad CRC/opcode/oversize), and the host↔device wire
format by shared-header CRC/struct round-trips and a BSL framing round-trip.

The register-level drivers behind the ⚠️/🔧 cells (MUSB, SDHCI-v40/SDMA,
ADI/PMIC/clock, USB-PHY and UFS bring-up) are transcribed from the vendor BSP's
register layouts and cross-checked against TF-A/U-Boot, but **cannot be declared
validated without the target hardware**. Points still to confirm per unit:

- the iRAM ceiling (`DA_IRAM_END`) — SC9832E is hardware-confirmed low-based
  (`0x5000`..`0x10000`); ums9230's load address is confirmed from the stock PAC
  and SRAM above `0x65010000` is demonstrably present (see `soc/ums9230/soc.mk`),
  while the sharkl5pro (ums512) 64 KiB-at-`0x50000000` assumption is still
  unconfirmed;
- that the BootROM accepts an unsigned payload (else the host `--exec-lr` secure
  path is needed; the UMS512 exec-LR slot is unconfirmed);
- the USB-PHY `usb_phy_init()` sequence — it is the vendor download agent's
  sequence plus the clock/power/isolation steps of the vendor kernel PHY driver.
  It always soft-resets the PHY, so the host sees the BootROM device drop off
  the bus and the agent enumerate afresh.

The payload is deliberately resilient: if platform/eMMC bring-up fails, USB
still comes up and the dispatch loop still runs, so `ping`, `pull-log` and
`read-reg`/`write-reg` are available for bring-up debugging (and the UART shows
the log live).
