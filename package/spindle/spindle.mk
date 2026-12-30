################################################################################
#
# spindle
#
################################################################################

SPINDLE_VERSION = 1
SPINDLE_SITE = $(BR2_EXTERNAL_SPINDLE_PATH)/src
SPINDLE_SITE_METHOD = local
SPINDLE_LICENSE = GPL-2.0+, MIT (libretro.h)
SPINDLE_DEPENDENCIES = alsa-lib stb

define SPINDLE_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) $(TARGET_CONFIGURE_OPTS) -C $(@D)
endef

define SPINDLE_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/fliplog $(TARGET_DIR)/usr/bin/fliplog
	$(INSTALL) -D -m 0755 $(@D)/spindle $(TARGET_DIR)/usr/bin/spindle
endef

$(eval $(generic-package))
