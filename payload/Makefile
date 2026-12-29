# Makefile for the Unisoc download-agent payload (bare-metal AArch64).
#
# Multi-SoC: select the target with SOC=<name> (default sc9832e). Each SoC
# supplies soc/<SOC>/soc.h (register facts + iRAM layout), soc/<SOC>/soc.mk
# (the iRAM numbers, single source of truth) and soc/<SOC>/plat.c (bring-up).
# Everything else (common/*.c, include/*.h) is shared across SoCs.
#
# Build:   make                         (SOC=sc9832e)
#          make SOC=ums512
#          make SOC=ums512 DA_LOAD_ADDRESS=0x...   (override iRAM load address)
#          make clean            (current SOC)   /   make clean-all
#
# Needs an AArch64 bare-metal / Linux-gnu cross toolchain on PATH. We link with
# ld directly (not the gcc driver) so no C runtime/collect2 is involved.

SOC ?= sc9832e

ifeq ($(wildcard soc/$(SOC)/soc.mk),)
$(error Unknown SOC '$(SOC)'. Available: $(notdir $(patsubst %/,%,$(dir $(wildcard soc/*/soc.mk)))))
endif
include soc/$(SOC)/soc.mk

CROSS_COMPILE ?= aarch64-linux-gnu-
CC      = $(CROSS_COMPILE)gcc
LD      = $(CROSS_COMPILE)ld
OBJCOPY = $(CROSS_COMPILE)objcopy
OBJDUMP = $(CROSS_COMPILE)objdump
SIZE    = $(CROSS_COMPILE)size

INC_DIR     = include
PROTO_DIR   = ../protocol
SOC_DIR     = soc/$(SOC)
BUILD_DIR   = build/$(SOC)

ASM_SRCS = common/boot.S
C_SRCS   = common/main.c common/log.c common/uart.c \
           common/emmc.c common/usb.c common/proto.c common/adi.c \
           common/mmu.c common/ufs.c \
           $(SOC_DIR)/plat.c

OBJS = $(BUILD_DIR)/boot.o \
       $(patsubst %.c,$(BUILD_DIR)/%.o,$(notdir $(C_SRCS)))

DEFS = -D__DA_PAYLOAD__ \
       -DDA_LOAD_ADDRESS=$(DA_LOAD_ADDRESS) \
       -DDA_IRAM_END=$(DA_IRAM_END) \
       -DDA_STACK_SIZE=$(DA_STACK_SIZE)

# A SoC whose soc.mk sets DA_IRAM_HARD_CEIL treats DA_IRAM_END as a hard
# boundary (ums9230: it is the base of the Non-Cacheable UFS DMA window); the
# linker script then asserts image+stack stay below it.
ifeq ($(DA_IRAM_HARD_CEIL),1)
DEFS += -DDA_IRAM_HARD_CEIL
endif

# -mstrict-align: boot.S leaves the MMU as the BootROM set it. With the MMU off
# all data accesses are Device memory, where an unaligned load/store faults.
CFLAGS = -march=armv8-a -mgeneral-regs-only -mstrict-align \
         -nostdlib -ffreestanding -fno-builtin -fno-common -fno-stack-protector \
         -ffunction-sections -fdata-sections \
         -fno-pic -fno-pie \
         -Os -std=gnu11 -Wall -Wextra -Werror \
         -I$(INC_DIR) -I$(SOC_DIR) -I$(PROTO_DIR) -I. $(DEFS)

ASFLAGS = $(CFLAGS)

LDSCRIPT = $(BUILD_DIR)/linker.lds
LDFLAGS  = -T $(LDSCRIPT) --gc-sections -Map=$(BUILD_DIR)/da.map -static --no-dynamic-linker --no-warn-rwx-segments

ELF = $(BUILD_DIR)/da.elf
BIN = $(BUILD_DIR)/da.bin

VPATH = common:$(SOC_DIR)

.PHONY: all clean clean-all size disasm
all: $(BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Preprocess the linker script (expands the DA_* numbers; -P drops line markers)
$(LDSCRIPT): linker.lds.in | $(BUILD_DIR)
	$(CC) -E -P -x c $(DEFS) linker.lds.in -o $@

$(BUILD_DIR)/%.o: %.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/boot.o: common/boot.S | $(BUILD_DIR)
	$(CC) $(ASFLAGS) -c $< -o $@

$(ELF): $(OBJS) $(LDSCRIPT)
	$(LD) $(LDFLAGS) $(OBJS) -o $@
	@echo "---- size (SOC=$(SOC)) ----"
	@$(SIZE) $@

$(BIN): $(ELF)
	$(OBJCOPY) -O binary $< $@
	@echo "---- payload (SOC=$(SOC)) ----"
	@ls -l $@

size: $(ELF)
	$(SIZE) $(ELF)

disasm: $(ELF)
	$(OBJDUMP) -d $(ELF) | less

clean:
	rm -rf $(BUILD_DIR)

clean-all:
	rm -rf build
