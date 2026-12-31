################################################################################
#
# arqpsx
#
################################################################################

# Just past v1.4.3, for two fixes in Fast mode's sound; the next release will have them
ARQPSX_VERSION = 6d7d9070f4ecd33ca1498d8485165189a3a02311
ARQPSX_SITE = https://github.com/Arqulation/arqPSX.git
ARQPSX_SITE_METHOD = git
ARQPSX_GIT_SUBMODULES = YES
ARQPSX_LICENSE = GPL-2.0+
ARQPSX_LICENSE_FILES = LICENSE
ARQPSX_BUILD_OPTS = --target arq_psx_libretro

define ARQPSX_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0644 $(ARQPSX_BUILDDIR)/arq_psx_libretro.so \
		$(TARGET_DIR)/usr/lib/libretro/arq_psx_libretro.so
endef

$(eval $(cmake-package))
