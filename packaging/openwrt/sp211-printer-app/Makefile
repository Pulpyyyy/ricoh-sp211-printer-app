# SPDX-License-Identifier: GPL-2.0-or-later
#
# The Ricoh SP 211 Printer Application, built from this repository.
#
# The sources are not downloaded: they are those of the repository that holds
# this feed, three directories up (packaging/openwrt/sp211-printer-app).
# The feed must therefore be used in place, inside its repository: with
# "src-link" in feeds.conf, or with openwrt/gh-action-sdk and the repository
# as FEED_DIR (see ../README.md). SP211_SRC_DIR=<path> points elsewhere.
#
# The repository's Makefile builds the binary; the package installs it itself.
# "make install" is not used: it installs the systemd unit and the
# /etc/default file of the Debian package.

include $(TOPDIR)/rules.mk

PKG_NAME:=sp211-printer-app
# The version of the last release (git tag v1.0.0); keep it in step with the
# tags. It is the version the application announces over IPP and MQTT.
PKG_VERSION:=1.0.0
PKG_RELEASE:=1

PKG_MAINTAINER:=Pulpyyyy <Pulpyyyy@users.noreply.github.com>
# The sources are GPL-2.0-or-later; the binary, linked with PAPPL
# (Apache-2.0), is distributed under GPL-3.0-or-later (NOTICE.md).
PKG_LICENSE:=GPL-3.0-or-later
PKG_LICENSE_FILES:=LICENSE LICENSE.GPL-3 NOTICE.md

SP211_SRC_DIR ?= $(realpath $(CURDIR)/../../..)
# Rebuilt when the sources change.
PKG_FILE_DEPENDS:=$(SP211_SRC_DIR)/Makefile $(SP211_SRC_DIR)/src $(SP211_SRC_DIR)/third_party

include $(INCLUDE_DIR)/package.mk

define Package/sp211-printer-app
  SECTION:=utils
  CATEGORY:=Utilities
  SUBMENU:=Printing
  TITLE:=IPP Everywhere printer application for the Ricoh SP 211
  URL:=https://github.com/Pulpyyyy/ricoh-sp211-printer-app
  DEPENDS:=+libpappl +libcups24 +libusb-1.0 +libmosquitto-ssl \
	+libavahi-client +avahi-dbus-daemon +libpthread
endef

define Package/sp211-printer-app/description
 A Printer Application built on PAPPL: Windows, macOS, iOS, Android and
 Home Assistant print to a Ricoh SP 211 on USB without any driver, and read
 its toner level and page counter over IPP. Optionally it publishes the
 printer to Home Assistant over MQTT. It listens on the IPP port, 631.
 This package holds the program only: no service is started yet.
endef

# musl gives a thread 128 KiB of stack by default, too little for PAPPL's
# client threads (libcups's httpPrintf() alone puts 64 KiB on the stack).
# musl takes the default size of new threads from the program's PT_GNU_STACK.
# The linker looks for the libraries that the dependencies need (libdbus for
# libavahi-client, for one) in the staging directory.
TARGET_CFLAGS += -Wall -Wextra
TARGET_LDFLAGS += -Wl,-z,stack-size=1048576 -Wl,-rpath-link=$(STAGING_DIR)/usr/lib

define Build/Prepare
	@[ -f "$(SP211_SRC_DIR)/src/sp211-printer-app.c" ] || { \
		echo "sp211-printer-app: no sources in '$(SP211_SRC_DIR)'; set SP211_SRC_DIR" >&2; \
		false; }
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) $(SP211_SRC_DIR)/Makefile $(SP211_SRC_DIR)/src $(SP211_SRC_DIR)/third_party \
		$(SP211_SRC_DIR)/LICENSE $(SP211_SRC_DIR)/LICENSE.GPL-3 $(SP211_SRC_DIR)/NOTICE.md \
		$(PKG_BUILD_DIR)/
endef

# The repository's Makefile takes CC on the command line, and CFLAGS,
# LDFLAGS and PKG_CONFIG (OpenWrt's pkg-config) from the environment.
define Build/Compile
	$(call Build/Compile/Default,build/sp211-printer-app MQTT=yes VERSION="$(PKG_VERSION)")
endef

define Package/sp211-printer-app/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/build/sp211-printer-app $(1)/usr/bin/
endef

$(eval $(call BuildPackage,sp211-printer-app))
