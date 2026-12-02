#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds the PAPPL that the Debian package links statically: the official
# release archive, verified, with hostname.patch, as libpappl.a.
#
#   packaging/pappl/build.sh PREFIX
#
# The version and the SHA-256 of the archive are those of the OpenWrt package
# (packaging/openwrt/pappl/Makefile), read from it, so that both stay the same.
# PAPPL_TARBALL=FILE takes an archive already downloaded (it is verified too).
#
# Needs: build-essential pkg-config dpkg-dev patch curl ca-certificates
# libcups2-dev libcupsimage2-dev libavahi-client-dev libgnutls28-dev
# libjpeg-dev libpng-dev libusb-1.0-0-dev libpam0g-dev zlib1g-dev
#
# Then: make PKG_CONFIG_PATH=PREFIX/lib/pkgconfig

set -eu

PREFIX=${1:?usage: packaging/pappl/build.sh PREFIX}
HERE=$(cd "$(dirname "$0")" && pwd)
RECIPE=$HERE/../openwrt/pappl/Makefile

VERSION=$(sed -n 's/^PKG_VERSION:=//p' "$RECIPE")
HASH=$(sed -n 's/^PKG_HASH:=//p' "$RECIPE")
[ -n "$VERSION" ] && [ -n "$HASH" ] || {
  echo "no PKG_VERSION or PKG_HASH in $RECIPE" >&2
  exit 1
}

mkdir -p "$PREFIX"
PREFIX=$(cd "$PREFIX" && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir "$WORK/download" "$WORK/source"

TARBALL=${PAPPL_TARBALL:-$WORK/download/pappl-$VERSION.tar.gz}
if [ -z "${PAPPL_TARBALL:-}" ]; then
  curl -fsSL --retry 3 -o "$TARBALL" \
    "https://github.com/michaelrsweet/pappl/releases/download/v$VERSION/pappl-$VERSION.tar.gz"
fi
echo "$HASH  $TARBALL" | sha256sum -c -
tar -xzf "$TARBALL" -C "$WORK/source"
cd "$WORK/source/pappl-$VERSION"
patch -p1 <"$HERE/hostname.patch"

# The hardening flags of Debian's own libpappl
eval "$(DEB_BUILD_MAINT_OPTIONS=hardening=+all dpkg-buildflags --export=sh)"

# The features of Debian's libpappl 1.3.1, which configure found by itself from
# its build dependencies (no OpenSSL there, so GnuTLS), and the paths its
# build gave it: state in /var, local socket in /run, TLS files in /etc/cups.
./configure \
  --prefix="$PREFIX" \
  --sysconfdir=/etc \
  --localstatedir=/var \
  --with-papplstatedir=/var \
  --with-papplsockdir=/run \
  --with-tls=gnutls \
  --with-dnssd=avahi \
  --enable-libjpeg \
  --enable-libpng \
  --enable-libusb \
  --enable-libpam \
  --disable-shared

# Only the library: the top directory also builds the test suite.
make -C pappl -j"$(nproc)"
make -C pappl install

mkdir -p "$PREFIX/share/doc/pappl"
install -m 644 LICENSE NOTICE "$PREFIX/share/doc/pappl/"

# What links with this library gets relro and bind now, as with the shared
# one, and only the libraries it uses.
sed -i 's/^Libs: /Libs: -Wl,--as-needed -Wl,-z,relro,-z,now /' "$PREFIX/lib/pkgconfig/pappl.pc"

echo "PAPPL $VERSION, static, in $PREFIX"
