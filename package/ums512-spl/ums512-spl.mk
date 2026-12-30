################################################################################
#
# ums512-spl
#
################################################################################

UMS512_SPL_VERSION = 59fd4f88d13ee98e6701afe62ea8d13477ca3ce4
UMS512_SPL_SITE = $(call github,beebono,ums512_spl,$(UMS512_SPL_VERSION))
UMS512_SPL_LICENSE = GPL-2.0+
UMS512_SPL_LICENSE_FILES = COPYING
UMS512_SPL_INSTALL_TARGET = NO
UMS512_SPL_INSTALL_IMAGES = YES

define UMS512_SPL_BUILD_CMDS
	cd $(@D) && CROSS_COMPILE="$(TARGET_CROSS)" ./build.sh cfw
	$(MAKE) -C $(@D)/monitor CROSS_COMPILE="$(TARGET_CROSS)" O=$(@D)/out/monitor
endef

define UMS512_SPL_INSTALL_IMAGES_CMDS
	$(INSTALL) -D -m 0644 $(@D)/out/cfw/spl_a_cfw.img $(BINARIES_DIR)/spindle-spl.img
	$(INSTALL) -D -m 0644 $(@D)/out/monitor/monitor.bin $(BINARIES_DIR)/monitor.bin
	$(INSTALL) -D -m 0644 $(@D)/scripts/mk_cfw_boot.py $(BINARIES_DIR)/mk_cfw_boot.py
endef

$(eval $(generic-package))
