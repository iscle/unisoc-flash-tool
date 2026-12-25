# Makefile for the SC9832E / SL8541E download-agent payload (bare-metal AArch64)
#
# Build:   make                         (load address 0x50003000)
#          make DA_LOAD_ADDRESS=0x...    (override iRAM load address)
#          make clean
#
# Needs an AArch64 bare-metal / Linux-gnu cross toolchain on PATH. We link with
# ld directly (not the gcc driver) so no C runtime/collect2 is involved.

CROSS_COMPILE ?= aarch64-linux-gnu-
CC      = $(CROSS_COMPILE)gcc
LD      = $(CROSS_COMPILE)ld
OBJCOPY = $(CROSS_COMPILE)objcopy
OBJDUMP = $(CROSS_COMPILE)objdump
SIZE    = $(CROSS_COMPILE)size

# iRAM layout (single source of truth; mirrored into config.h via -D below).
DA_LOAD_ADDRESS ?= 0x50003000
DA_IRAM_END     ?= 0x50010000
DA_STACK_SIZE   ?= 0x2000

SRC_DIR   = src
INC_DIR   = include
BUILD_DIR = build

ASM_SRCS = $(SRC_DIR)/boot.S
C_SRCS   = $(SRC_DIR)/main.c $(SRC_DIR)/log.c $(SRC_DIR)/plat.c \
           $(SRC_DIR)/emmc.c $(SRC_DIR)/usb.c $(SRC_DIR)/proto.c

OBJS = $(BUILD_DIR)/boot.o \
       $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(C_SRCS))

DEFS = -D__DA_PAYLOAD__ \
       -DDA_LOAD_ADDRESS=$(DA_LOAD_ADDRESS) \
       -DDA_IRAM_END=$(DA_IRAM_END) \
       -DDA_STACK_SIZE=$(DA_STACK_SIZE)

CFLAGS = -march=armv8-a -mgeneral-regs-only \
         -nostdlib -ffreestanding -fno-builtin -fno-common -fno-stack-protector \
         -ffunction-sections -fdata-sections \
         -fno-pic -fno-pie \
         -Os -std=gnu11 -Wall -Wextra -Werror \
         -I$(INC_DIR) -I. $(DEFS)

ASFLAGS = $(CFLAGS)

LDSCRIPT = $(BUILD_DIR)/linker.lds
LDFLAGS  = -T $(LDSCRIPT) --gc-sections -Map=$(BUILD_DIR)/da.map -static --no-dynamic-linker --no-warn-rwx-segments

ELF = $(BUILD_DIR)/da.elf
BIN = $(BUILD_DIR)/da.bin

.PHONY: all clean size disasm
all: $(BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Preprocess the linker script (expands the DA_* numbers; -P drops line markers)
$(LDSCRIPT): linker.lds.in | $(BUILD_DIR)
	$(CC) -E -P -x c $(DEFS) linker.lds.in -o $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/boot.o: $(SRC_DIR)/boot.S | $(BUILD_DIR)
	$(CC) $(ASFLAGS) -c $< -o $@

$(ELF): $(OBJS) $(LDSCRIPT)
	$(LD) $(LDFLAGS) $(OBJS) -o $@
	@echo "---- size ----"
	@$(SIZE) $@

$(BIN): $(ELF)
	$(OBJCOPY) -O binary $< $@
	@echo "---- payload ----"
	@ls -l $@

size: $(ELF)
	$(SIZE) $(ELF)

disasm: $(ELF)
	$(OBJDUMP) -d $(ELF) | less

clean:
	rm -rf $(BUILD_DIR)
