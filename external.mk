# SPDX-License-Identifier: GPL-2.0-or-later
include $(sort $(wildcard $(BR2_EXTERNAL_SPINDLE_PATH)/package/*/*.mk))

# The SPL loads one kernel image and no ramdisk, so the first stage is built
# into the kernel (CONFIG_INITRAMFS_SOURCE): one static program that mounts the
# system partition and starts it.
SPINDLE_INITRAMFS = $(BR2_EXTERNAL_SPINDLE_PATH)/board/rg-rotate/initramfs
define SPINDLE_BUILD_INITRAMFS
	$(TARGET_CC) -Os -s -static -Wall -Wextra -o $(@D)/spindle-init $(SPINDLE_INITRAMFS)/init.c
	cp $(SPINDLE_INITRAMFS)/spindle-initramfs.list $(@D)/
endef
LINUX_PRE_BUILD_HOOKS += SPINDLE_BUILD_INITRAMFS
