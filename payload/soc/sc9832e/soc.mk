# iRAM layout for SC9832E / SL8541E (sharkle) — single source of truth.
# These are passed as -D to both the C compiler and the linker-script cpp pass,
# and mirrored as #ifndef fallbacks in soc.h.
#
# HARDWARE-VERIFIED: the BootROM downloads and executes the first stage at
# 0x5000 (the stock FDL1 base in the firmware XML; confirmed on a real
# SL8541E/SC9832E). The on-chip iRAM is low-based here; 0x50000000 is NOT RAM
# (it is the CryptoCell secure peripheral and faults the CPU). An earlier guess
# of 0x50003000 for the load address was wrong and the payload never ran.
# The iRAM top is conservatively 0x10000; the stock 38.5 KB FDL1 proves at
# least 0x5000..0xE664 is usable download/execute space.
DA_LOAD_ADDRESS ?= 0x5000
DA_IRAM_END     ?= 0x10000
DA_STACK_SIZE   ?= 0x2000
