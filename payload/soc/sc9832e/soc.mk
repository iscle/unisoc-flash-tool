# iRAM layout for SC9832E / SL8541E (sharkle) — single source of truth.
# These are passed as -D to both the C compiler and the linker-script cpp pass,
# and mirrored as #ifndef fallbacks in soc.h.
DA_LOAD_ADDRESS ?= 0x50003000
DA_IRAM_END     ?= 0x50010000
DA_STACK_SIZE   ?= 0x2000
