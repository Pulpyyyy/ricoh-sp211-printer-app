# SPDX-License-Identifier: GPL-2.0-or-later
#
# PAPPL, the Printer Application Framework, as a shared library.
# Not in the OpenWrt feeds; built here on libcups24 (CUPS 2.4, OpenSSL).

include $(TOPDIR)/rules.mk

PKG_NAME:=pappl
PKG_VERSION:=1.4.13
PKG_RELEASE:=1

PKG_SOURCE:=$(PKG_NAME)-$(PKG_VERSION).tar.gz
PKG_SOURCE_URL:=https://github.com/michaelrsweet/pappl/releases/download/v$(PKG_VERSION)/
PKG_HASH:=f8d955949dfe7f9377e65df7f280df6789d8a5c0ac3566ce346dfc2fd1cbc79e

PKG_MAINTAINER:=Pulpyyyy <Pulpyyyy@users.noreply.github.com>
PKG_LICENSE:=Apache-2.0
PKG_LICENSE_FILES:=LICENSE NOTICE

PKG_INSTALL:=1
PKG_BUILD_PARALLEL:=1

include $(INCLUDE_DIR)/package.mk

define Package/libpappl
  SECTION:=libs
  CATEGORY:=Libraries
  SUBMENU:=Printing
  TITLE:=Printer Application Framework
  URL:=https://www.msweet.org/pappl/
  DEPENDS:=+libcups24 +libopenssl +libavahi-client +libusb-1.0 \
	+libjpeg-turbo +libpng +zlib +libpthread
endef

define Package/libpappl/description
 PAPPL is a C library for printer applications: IPP Everywhere printers with
 a web interface, DNS-SD (Avahi) and USB (libusb) devices. Built with TLS
 (OpenSSL) and with JPEG and PNG printing.
endef

# TLS is required by PAPPL 1.4. PAM, which OpenWrt does not install by
# default, is left out.
CONFIGURE_ARGS += \
	--with-tls=openssl \
	--with-dnssd=avahi \
	--enable-libjpeg \
	--enable-libpng \
	--enable-libusb \
	--disable-libpam \
	--disable-static

# The linker looks for the libraries that the dependencies need (libdbus for
# libavahi-client, for one) in the staging directory.
TARGET_LDFLAGS += -Wl,-rpath-link=$(STAGING_DIR)/usr/lib

# PAPPL links libpappl.so.1 with DSOFLAGS, not LDFLAGS.
CONFIGURE_VARS += \
	PKGCONFIG="$(PKG_CONFIG)" \
	DSOFLAGS="$(TARGET_LDFLAGS)"

# Only the library: the top directory also builds the test suite, and
# installs the documentation and man pages.
MAKE_PATH:=pappl

define Build/InstallDev
	$(INSTALL_DIR) $(1)/usr/include
	$(CP) $(PKG_INSTALL_DIR)/usr/include/pappl $(1)/usr/include/
	$(INSTALL_DIR) $(1)/usr/lib
	$(CP) $(PKG_INSTALL_DIR)/usr/lib/libpappl.so* $(1)/usr/lib/
	$(INSTALL_DIR) $(1)/usr/lib/pkgconfig
	$(INSTALL_DATA) $(PKG_INSTALL_DIR)/usr/lib/pkgconfig/pappl.pc $(1)/usr/lib/pkgconfig/
endef

define Package/libpappl/install
	$(INSTALL_DIR) $(1)/usr/lib
	$(CP) $(PKG_INSTALL_DIR)/usr/lib/libpappl.so.* $(1)/usr/lib/
endef

$(eval $(call BuildPackage,libpappl))
