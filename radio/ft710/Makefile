CROSS     ?= arm-none-eabi-
BUILD_DIR ?= ../../build/ft710
COMMON    := ../common
CC        := $(CROSS)gcc
OBJCOPY   := $(CROSS)objcopy

CFLAGS  := -mcpu=cortex-a9 -mthumb -Os -Wall -Wextra \
           -ffreestanding -fno-builtin -fno-pic -fno-common \
           -ffunction-sections -fdata-sections -flto -I. -I$(COMMON)
LDFLAGS := -flto -T sd_plugin.ld -nostdlib -Wl,--gc-sections \
           -Wl,--defsym,PLUGIN_BASE=0x20920000 -Wl,--defsym,BSS_BASE=0x20960000 \
           -Wl,-Map=$(BUILD_DIR)/PLUGIN0.map

SRC := $(COMMON)/spot_overlay.c spot_plugin.c $(COMMON)/minilibc.c $(COMMON)/spot_api.S
HDR := $(COMMON)/spot_overlay.h $(COMMON)/spot_protocol.h $(COMMON)/spot_plugin_api.h sd_plugin.ld

all: $(BUILD_DIR)/PLUGIN0.BIN

$(BUILD_DIR)/PLUGIN0.elf: $(SRC) $(HDR)
	mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SRC) -lgcc

$(BUILD_DIR)/PLUGIN0.BIN: $(BUILD_DIR)/PLUGIN0.elf
	$(OBJCOPY) -O binary $< $@
	@echo "PLUGIN0.BIN: $$(wc -c < $@) bytes @ 0x20920000 (SD slot 0)"

clean:
	rm -f $(BUILD_DIR)/PLUGIN0.elf $(BUILD_DIR)/PLUGIN0.BIN $(BUILD_DIR)/PLUGIN0.map

.PHONY: all clean
