# sc9832e-dl — host tool

C + libusb-1.0 host tool for the SC9832E / SL8541E download agent. It speaks
**two** protocols:

- **stage 0** — the stock Spreadtrum/Unisoc **BSL loader** handshake, to upload
  our payload into iRAM and execute it (`load`). HDLC-ish framing (0x7e/0x7d),
  big-endian u16 type/size, CRC-16/XMODEM checksum, `CONNECT → START_DATA →
  MIDST_DATA… → END_DATA → EXEC_DATA`.
- **stage 1** — the agent's own framed, CRC-checked protocol (`da_proto.h`),
  once the payload is running.

The transport, loader and protocol client are cleanly separated
(`usb_transport.c`, `bsl.c`, `daclient.c`), with GPT handling in `gpt.c` and the
CLI in `main.c`. The wire-format and CRC headers are shared with the payload
(`../include/da_proto.h`, `../include/da_crc.h`) so both ends can never drift.

## Build

```bash
make           # needs libusb-1.0 dev (Fedora: dnf install libusb1-devel)
```

Produces `./sc9832e-dl`.

## Usage

```
sc9832e-dl [--wait MS] <command> [args]

Loader (device in BootROM download mode, 1782:4d00):
  load <payload.bin> [addr] [--exec-lr [slot]]   upload to iRAM and run
  autoload <payload.bin> [addr] -- <cmd> [args]  load then run an agent command

Agent (payload running):
  info                              chip/eMMC info, max chunk, capacity, CID
  ping                              liveness
  gpt                               read + print the GPT
  read  <part> <lba> <count> [-o f] raw block read   (part: user/boot1/boot2/rpmb)
  write <part> <lba> <file>         raw block write
  erase <part> <lba> <count>        erase/trim
  dump  <name> -o <file>            resolve a GPT partition and read it out
  flash <name> <file>               resolve a GPT partition and write an image
  pull-log [-o file]                fetch the device iRAM log
  read-reg  <addr>                  32-bit MMIO peek
  write-reg <addr> <val>            32-bit MMIO poke
  reset [normal|loader]             reboot the device
```

Examples:

```bash
sudo ./sc9832e-dl load ../build/da.bin         # inject + run the DA
sudo ./sc9832e-dl info
sudo ./sc9832e-dl gpt
sudo ./sc9832e-dl flash system system.img      # resolve 'system' via GPT, write
sudo ./sc9832e-dl dump boot -o boot.img
sudo ./sc9832e-dl read user 0 1 -o mbr.bin
sudo ./sc9832e-dl autoload ../build/da.bin -- info
```

Root (or a udev rule for `1782:4d00`) is required for raw USB access.

## Notes

- `--exec-lr` enables the BootROM saved-LR overwrite used on secure/CID-locked
  SC9832E units (slot `0x4f18`, entry `addr+0x200`). Plain `load` suffices on an
  unlocked unit.
- After `load`, stage-1 commands re-issue SET_CONFIGURATION (the agent arms its
  bulk endpoints in its SET_CONFIGURATION handler) and then `HELLO`.
- All transfers are auto-chunked to the device's reported `max_chunk`; each
  chunk is an independent, absolutely-addressed, CRC-checked frame, so a failed
  chunk is retried without resetting the device.
