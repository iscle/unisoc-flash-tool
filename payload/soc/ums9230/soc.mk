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
# DA_IRAM_END is a conservative ceiling on the SRAM the payload image uses: the
# stock FDL1 image alone reaches 0x6500f6e8 (0x65000800 + 0xeee8) and then needs
# its own stack/bss above that, so the usable SRAM demonstrably extends past
# 0x65010000 (and the vendor UFS SPL even stages descriptors at 0x65011800).
# The payload (~44 KiB incl. frame / eMMC buffers, stack, and the three-level
# page tables -- now with an L3 table to carve the UFS uncached DMA window) ends
# (image + stack) at ~0x65011040. On ums9230 this ceiling doubles as
# UFS_DMA_BASE (soc.h): the Non-Cacheable UFS descriptor window begins here, so
# the ceiling is set one page above the image end to keep the window clear of
# the stack. A linker ASSERT fails the build if image+stack ever reach it.
# Override on the bench if a unit differs:
#   make SOC=ums9230 DA_LOAD_ADDRESS=0x...    (payload)
#   unisoc-dl --soc ums9230 ...               (host profile must match)
DA_LOAD_ADDRESS ?= 0x65000800
DA_IRAM_END     ?= 0x65012000
DA_STACK_SIZE   ?= 0x1000

# DA_IRAM_END is a HARD ceiling here: it is also UFS_DMA_BASE (the Non-Cacheable
# UFS DMA window). Have the linker fail the build if image+stack reach it, so a
# future bss/stack growth can never silently corrupt the descriptor window.
DA_IRAM_HARD_CEIL := 1
