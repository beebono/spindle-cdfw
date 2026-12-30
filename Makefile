# SPDX-License-Identifier: GPL-2.0-or-later
#
#   make              build the image (build/output/images)
#   make menuconfig, make linux-rebuild, ...   any Buildroot target
#   make flash PAC=/path/to/stock.pac          write it to a console in FDL mode
#
# BUILD is where Buildroot, the downloads and the output go (about 15 GB).
BR_VERSION := 2026.02.3
BR_URL := https://gitlab.com/buildroot.org/buildroot.git
BUILD ?= $(CURDIR)/build
BR_DIR := $(BUILD)/buildroot-$(BR_VERSION)
OUT := $(BUILD)/output
DEFCONFIG := spindle_rg-rotate_defconfig
BR = $(MAKE) -C $(BR_DIR) O=$(OUT) BR2_EXTERNAL=$(CURDIR) BR2_DL_DIR=$(BUILD)/dl

.PHONY: all flash
# Buildroot does not notice changes in src/ by itself
all: $(OUT)/.config
	$(BR) spindle-rebuild
	$(BR)

$(BR_DIR):
	git clone --depth 1 -b $(BR_VERSION) $(BR_URL) $@

$(OUT)/.config: configs/$(DEFCONFIG) | $(BR_DIR)
	$(BR) $(DEFCONFIG)

flash:
	board/rg-rotate/flash/flash.sh "$(PAC)" $(OUT)/images

Makefile configs/$(DEFCONFIG): ;

%: $(OUT)/.config
	$(BR) $@
