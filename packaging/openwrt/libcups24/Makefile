# SPDX-License-Identifier: GPL-2.0-or-later
#
# The CUPS 2.4 client library, with TLS (OpenSSL), for PAPPL.
#
# The packages feed has its own "libcups" (CUPS 2.2.12): it is BUILDONLY, so
# never installed on a device, and built without TLS, so without IPPS or
# HTTPS. This package builds the library alone from CUPS 2.4, under another
# name, so that the two packages do not share a name when both feeds are
# declared. They must still not be built in the same tree: both stage
# libcups.so.2 and the cups/ headers.

include $(TOPDIR)/rules.mk

PKG_NAME:=libcups24
PKG_VERSION:=2.4.20
PKG_RELEASE:=1

PKG_SOURCE:=cups-$(PKG_VERSION)-source.tar.gz
PKG_SOURCE_URL:=https://github.com/OpenPrinting/cups/releases/download/v$(PKG_VERSION)/
PKG_HASH:=ab4d9cd7f3e58060091d2b24972223d6401675f11c49b65abf4f6ef31dea22ff
PKG_BUILD_DIR:=$(BUILD_DIR)/cups-$(PKG_VERSION)

PKG_MAINTAINER:=Pulpyyyy <Pulpyyyy@users.noreply.github.com>
PKG_LICENSE:=Apache-2.0
PKG_LICENSE_FILES:=LICENSE NOTICE
PKG_CPE_ID:=cpe:/a:openprinting:cups

PKG_INSTALL:=1
PKG_BUILD_PARALLEL:=1

include $(INCLUDE_DIR)/package.mk

define Package/libcups24
  SECTION:=libs
  CATEGORY:=Libraries
  SUBMENU:=Printing
  TITLE:=CUPS 2.4 client library, with TLS
  URL:=https://openprinting.github.io/cups/
  DEPENDS:=+libopenssl +zlib +libpthread
  # Documents the clash only: the packages feed's libcups is BUILDONLY and
  # has no Kconfig symbol, so this check never fires against it.
  CONFLICTS:=libcups
endef

define Package/libcups24/description
 The library of CUPS 2.4 (libcups.so.2) alone, with TLS through OpenSSL:
 IPP, IPPS, HTTP and HTTPS, and the raster functions. No scheduler, filter,
 backend or command. It is what PAPPL needs.
endef

# --libdir: without it, configure picks /usr/lib64 when the build machine
# has that directory.
# --sysconfdir: libcups and PAPPL keep the TLS credentials in /etc/cups/ssl.
# --with-dnssd=no: PAPPL does its own DNS-SD; libcups only needs it to
# browse for printers, which nothing here does. CUPS 2.4.20 does not build
# this way: patches/001-fix-build-without-dnssd.patch is the upstream fix
# (OpenPrinting/cups issue #1739, commit 23a183b), for the next 2.4 release.
CONFIGURE_ARGS += \
	--libdir=/usr/lib \
	--sysconfdir=/etc \
	--with-components=libcups \
	--with-tls=openssl \
	--with-dnssd=no \
	--with-languages=none \
	--disable-dbus \
	--disable-libusb \
	--disable-gssapi \
	--disable-pam \
	--disable-acl

# The linker looks for the libraries that libssl and libcrypto need in the
# staging directory.
TARGET_LDFLAGS += -Wl,-rpath-link=$(STAGING_DIR)/usr/lib

# CUPS links libcups.so.2 with DSOFLAGS, not LDFLAGS.
CONFIGURE_VARS += \
	PKGCONFIG="$(PKG_CONFIG)" \
	DSOFLAGS="$(TARGET_LDFLAGS)"

# CUPS installs with "install-sh -s", which would run the build machine's
# strip on the target's library. OpenWrt strips the package itself.
define Build/Install
	$(call Build/Install/Default,STRIPPROG=true install)
endef

define Build/InstallDev
	$(INSTALL_DIR) $(1)/usr/include
	$(CP) $(PKG_INSTALL_DIR)/usr/include/cups $(1)/usr/include/
	$(INSTALL_DIR) $(1)/usr/lib
	$(CP) $(PKG_INSTALL_DIR)/usr/lib/libcups.so* $(1)/usr/lib/
	$(INSTALL_DIR) $(1)/usr/lib/pkgconfig
	$(INSTALL_DATA) $(PKG_INSTALL_DIR)/usr/lib/pkgconfig/cups.pc $(1)/usr/lib/pkgconfig/
endef

define Package/libcups24/install
	$(INSTALL_DIR) $(1)/usr/lib
	$(CP) $(PKG_INSTALL_DIR)/usr/lib/libcups.so.* $(1)/usr/lib/
endef

$(eval $(call BuildPackage,libcups24))
