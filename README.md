# SC9832E / SL8541E eMMC Download Agent

A from-scratch bare-metal download-agent (DA) payload for the Unisoc/Spreadtrum
**SC9832E (SharkLE)** / marketed **SL8541E**, plus a from-scratch host tool. The
payload runs from on-chip iRAM (no DRAM) and exposes direct raw eMMC
read/write/erase, partition access and a self-log over USB, for installing a
user-built OS onto the device. Implements
`sc9832e-emmc-loader-DESIGN-standalone.md`.

```
da/
├── config.h            iRAM layout, buffer sizes, hardware bases
├── linker.lds.in       iRAM link script (preprocessed by the Makefile)
├── Makefile            builds the payload (links with ld directly)
├── include/            types, io/util, log, plat, emmc, usb, proto
│   ├── da_proto.h       SHARED wire protocol (also used by the host tool)
│   └── da_crc.h         SHARED CRC-16/CRC-32 (also used by the host tool)
├── src/
│   ├── boot.S           EL-agnostic AArch64 entry, iRAM stack, BSS clear
│   ├── plat.c           ADI + SC2721 PMIC eMMC LDO + eMMC clocks (no DRAM)
│   ├── log.c            iRAM ring-buffer log
│   ├── emmc.c           SDHCI-v40 / SDMA driver (read/write/erase/partition)
│   ├── usb.c            MUSB HS bulk device + Spreadtrum DMA linklist
│   ├── proto.c          framing, CRC, recovery state machine, dispatch
│   └── main.c           bring-up + dispatch loop
└── host/               C + libusb host tool (see host/README.md)
```

## What it does (design highlights)

- **No DRAM.** The payload never initialises or uses LPDDR. Everything lives in
  the 64 KiB iRAM window; the tool is USB-bound (~40 MB/s, USB2-HS) and eMMC
  SDMA keeps the pipe fed. Current footprint ≈ 48.6 KiB of the 52 KiB usable
  iRAM budget (load address `0x50003000`).
- **EL-agnostic boot.** `boot.S` reads `CurrentEL` and sets up VBAR/FP/counter
  for EL3/EL2/EL1; the stack stays in iRAM (never the stock DDR stack).
- **Always recoverable without reset.** Every command is stateless and
  absolutely addressed (`{partition, lba, count}`). Any malformed / truncated /
  bad-CRC / unexpected frame flushes the OUT endpoint, emits a typed NAK and
  returns to idle. All receive waits are timeout-bounded; a MAGIC rescan
  re-aligns a desynced byte stream.
- **Self-logging.** A 4 KiB iRAM ring captures every init step and error; fetch
  it any time (even after a failure) with `pull-log` (DUMP_LOG).
- **Framed wire protocol** (`da_proto.h`): magic + version + seq + opcode +
  flags + length + header-CRC16 + payload + payload-CRC32. One framed message =
  one USB bulk transfer. GPT / partition-name resolution lives host-side over
  raw block I/O, keeping the device minimal.

## Building the payload

Needs an AArch64 cross toolchain (`aarch64-linux-gnu-` or `aarch64-none-elf-`).
On Fedora: `dnf install gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu`.

```bash
make                         # -> build/da.bin (load 0x50003000)
make DA_LOAD_ADDRESS=0x...   # override the iRAM load address
make clean
```

The Makefile compiles with gcc but **links with `ld` directly** (no C runtime /
collect2), which is the robust pattern for a freestanding image.

> The load address `0x50003000` is the design's best estimate (above the
> BootROM's low-iRAM scratch). It is the one value the **BootROM compatibility
> check** must confirm on a real unit (see the standalone design, step 0); pass
> `DA_LOAD_ADDRESS=` if it differs.

## Running

1. Put the device in BootROM USB download mode (it enumerates as `1782:4d00`).
2. `host/sc9832e-dl load build/da.bin` — uploads the payload into iRAM via the
   stock BSL loader handshake and executes it.
3. `host/sc9832e-dl info|gpt|read|write|flash|dump|erase|pull-log|...` — talk to
   the running agent with the custom protocol.

Or in one shot: `host/sc9832e-dl autoload build/da.bin -- info`.

## Protocol opcodes

`HELLO READ WRITE ERASE DUMP_LOG PING RESYNC READ_REG WRITE_REG RESET`
(see `include/da_proto.h`). READ/WRITE/ERASE operate on ≤ `DA_MAX_CHUNK`
(8 KiB = 16 blocks) per frame; the host splits larger transfers.

## Status / what is verified here vs. on hardware

Built clean (`-Wall -Wextra -Werror`) for AArch64. The protocol engine was
verified by a **host-side loopback** of the real `src/proto.c` against mock
USB/eMMC/log (HELLO/READ/WRITE byte-exact; NAK on bad CRC/opcode/oversize), and
the host↔device wire format by shared-header CRC/struct round-trips and a BSL
framing round-trip.

The register-level drivers (MUSB, SDHCI-v40/SDMA, ADI/PMIC/clock bring-up) are
transcribed from the vendor BSP's register layouts and init sequences and
**cannot be validated without the target hardware**. Known points to confirm on
the unit, carried from the design: the exact iRAM load address, that the
BootROM loads an unsigned payload (else the `--exec-lr` secure path is needed),
and the eMMC/USB behaviour under real DMA. The payload is deliberately resilient
here: if platform/eMMC bring-up fails, USB still comes up and the dispatch loop
still runs so `ping`, `pull-log` and `read-reg`/`write-reg` are available for
bring-up debugging.
