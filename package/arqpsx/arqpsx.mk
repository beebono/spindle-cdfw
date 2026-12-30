################################################################################
#
# arqpsx
#
################################################################################

# v1.4, on purpose: main has moved past it
ARQPSX_VERSION = 2ad95bcac0af7555ad80021bcdd7b7a08870ffe8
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
