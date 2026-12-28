# iRAM layout for UMS512 (sharkl5pro, Tiger T610/T618) — single source of truth.
# iRAM base is 0x50000000 (same family as sharkle); we use the same geometry.
# DA_IRAM_END is the conservative 64 KiB ceiling to confirm on hardware.
DA_LOAD_ADDRESS ?= 0x50003000
DA_IRAM_END     ?= 0x50010000
DA_STACK_SIZE   ?= 0x1000
