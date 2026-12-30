################################################################################
#
# fliplog
#
################################################################################

FLIPLOG_VERSION = 1
FLIPLOG_SITE = $(BR2_EXTERNAL_SPINDLE_PATH)/package/fliplog/src
FLIPLOG_SITE_METHOD = local
FLIPLOG_LICENSE = GPL-2.0+

define FLIPLOG_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -Wall -Wextra $(TARGET_LDFLAGS) -o $(@D)/fliplog $(@D)/fliplog.c
endef

define FLIPLOG_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/fliplog $(TARGET_DIR)/usr/bin/fliplog
endef

$(eval $(generic-package))
