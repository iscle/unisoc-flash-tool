# iRAM layout for UMS9230 (qogirl6/SharkL6, Tiger T606/T612/T616).
# UNCONFIRMED from source: the chipram/FDL tree for UMS9230 was not available,
# so the BootROM BSL download address is a placeholder in the SharkL6 AON
# public-SRAM region (0x6500_0000). Confirm at bench and override both sides:
#   make SOC=ums9230 DA_LOAD_ADDRESS=0x...    (payload)
#   unisoc-dl --soc ums9230 ...               (host profile must match)
DA_LOAD_ADDRESS ?= 0x65000000
DA_IRAM_END     ?= 0x65010000
DA_STACK_SIZE   ?= 0x1000
