# iRAM layout for UMS9230 (qogirl6/SharkL6, Tiger T606/T612/T616).
#
# CONFIRMED from the stock ums9230_6h10 firmware PAC
# (DOOGEE Note56X Pro, DOOGEE-Note56X Pro-EEA-Android16.0-20251017.pac). Its
# download XML gives the BootROM BSL load address as the FDL1 "Base":
#     FDL1  Base = 0x65000800   (this value)
#     FDL2  Base = 0x9EFFFE00   (DRAM; stock lk/u-boot)
#     SPL   Base = 0x80000000   (DRAM; splloader)
# The low 0x800 of the SharkL6 AON public SRAM (0x6500_0000) is reserved by the
# BootROM, so the stock signed FDL1 (a 0x200-DHTB-headed image, 0xeee8 bytes)
# loads at 0x65000800 and the BootROM stages any downloaded image there. Our
# header-less payload links and enters at this same base.
#
# DA_IRAM_END is a conservative ceiling: the stock FDL1 image alone reaches
# 0x6500f6e8 (0x65000800 + 0xeee8) and then needs its own stack/bss above that,
# so the usable SRAM extends past 0x65010000; our payload (~40 KiB incl. frame /
# eMMC buffers, stack and page tables) fits inside 0x65000800..0x65010000.
# Override either side on the bench if a unit differs:
#   make SOC=ums9230 DA_LOAD_ADDRESS=0x...    (payload)
#   unisoc-dl --soc ums9230 ...               (host profile must match)
DA_LOAD_ADDRESS ?= 0x65000800
DA_IRAM_END     ?= 0x65010000
DA_STACK_SIZE   ?= 0x1000
