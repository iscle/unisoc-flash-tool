# Host tool for the SC9832E / SL8541E download agent (C + libusb-1.0).

CC      ?= cc
PKGCONF ?= pkg-config

BIN      = sc9832e-dl
BUILD    = build
SRC      = src/usb_transport.c src/bsl.c src/daclient.c src/gpt.c src/main.c
OBJ      = $(patsubst src/%.c,$(BUILD)/%.o,$(SRC))

# Shared wire-protocol + CRC headers live in the payload tree.
SHARED_INC = ../include

CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Iinclude -I$(SHARED_INC) \
           $(shell $(PKGCONF) --cflags libusb-1.0)
LDLIBS  += $(shell $(PKGCONF) --libs libusb-1.0)

.PHONY: all clean
all: $(BIN)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BIN): $(OBJ)
	$(CC) $(OBJ) $(LDLIBS) -o $@
	@echo "built ./$(BIN)"

clean:
	rm -rf $(BUILD) $(BIN)
