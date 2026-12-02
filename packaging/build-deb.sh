#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds the Debian package of sp211-printer-app for the machine it runs on.
#
#   packaging/build-deb.sh VERSION
#
# The package links PAPPL statically, built here from its release archive
# (packaging/pappl/build.sh, which downloads it; the Debian packages it needs
# are listed there). Needs also: libmosquitto-dev python3.
# Writes build/sp211-printer-app_VERSION_ARCH.deb. The package's dependencies
# are computed by dpkg-shlibdeps from the libraries the binary uses.
# The PAPPL stays in build/pappl, for the end-to-end test:
#   make e2e MQTT=yes PKG_CONFIG_PATH=build/pappl/lib/pkgconfig

set -eu

VERSION=${1:?usage: packaging/build-deb.sh VERSION}
NAME=sp211-printer-app
ARCH=$(dpkg --print-architecture)
TOP=$(cd "$(dirname "$0")/.." && pwd)
STAGE=$TOP/build/deb/$NAME
OUT=$TOP/build/${NAME}_${VERSION}_${ARCH}.deb
PAPPL=$TOP/build/pappl

cd "$TOP"
make clean
sh packaging/pappl/build.sh "$PAPPL"
PKG_CONFIG_PATH=$PAPPL/lib/pkgconfig
export PKG_CONFIG_PATH
PAPPL_VERSION=$(pkg-config --modversion pappl)
make build/sp211-printer-app MQTT=yes VERSION="$VERSION"
make test
rm -rf "$STAGE"
make install DESTDIR="$STAGE" PREFIX=/usr SYSTEMD_UNITDIR=/usr/lib/systemd/system MQTT=yes VERSION="$VERSION"

# The binary announces the PAPPL built above and loads no libpappl. The
# second test is also the one of the postrm script below.
BIN=$STAGE/usr/bin/$NAME
grep -aq "PAPPL/$PAPPL_VERSION CUPS" "$BIN" || {
  echo "$BIN is not built with PAPPL $PAPPL_VERSION" >&2
  exit 1
}
if grep -aq 'libpappl\.so' "$BIN"; then
  echo "$BIN needs a shared libpappl" >&2
  exit 1
fi
strip "$BIN"

# Home Assistant blueprint, for the plug
install -d "$STAGE/usr/share/$NAME"
install -m 644 homeassistant/blueprints/sp211_power.yaml "$STAGE/usr/share/$NAME/"

# Documentation and licenses
DOC=$STAGE/usr/share/doc/$NAME
install -d "$DOC"
install -m 644 README.md NOTICE.md CHANGELOG.md docs/MQTT.md "$DOC/"
install -m 644 "$PAPPL/share/doc/pappl/LICENSE" "$DOC/PAPPL-LICENSE"
install -m 644 "$PAPPL/share/doc/pappl/NOTICE" "$DOC/PAPPL-NOTICE"
install -m 644 packaging/pappl/hostname.patch "$DOC/PAPPL-hostname.patch"
{
  printf 'Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/\n'
  printf 'Upstream-Name: %s\nSource: https://github.com/Pulpyyyy/ricoh-sp211-printer-app\n\n' "$NAME"
  printf 'Files: *\nLicense: GPL-2.0-or-later\n'
  printf ' The source files are under GPL-2.0-or-later; the sp211-printer-app binary,\n'
  printf ' linked with PAPPL (Apache-2.0), is distributed under GPL-3.0-or-later.\n'
  printf ' See NOTICE.md for the origin of each part, and /usr/share/common-licenses/GPL-2\n'
  printf ' and /usr/share/common-licenses/GPL-3 for the license texts.\n'
  printf '\nFiles: usr/bin/%s (PAPPL %s, linked statically)\n' "$NAME" "$PAPPL_VERSION"
  printf 'Copyright: 2020-2026 Michael R Sweet\n 2007-2019 Apple Inc.\n 1997-2007 Easy Software Products\n'
  printf 'License: Apache-2.0 with PAPPL exceptions\n'
  printf ' Source: https://github.com/michaelrsweet/pappl, release v%s, changed by\n' "$PAPPL_VERSION"
  printf ' PAPPL-hostname.patch. See PAPPL-NOTICE and PAPPL-LICENSE in this directory,\n'
  printf ' and /usr/share/common-licenses/Apache-2.0.\n'
} > "$DOC/copyright"
chmod 644 "$DOC/copyright"

# Dependencies of the binary, as dpkg-shlibdeps finds them
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/debian"
printf 'Source: %s\n\nPackage: %s\nArchitecture: any\n' "$NAME" "$NAME" > "$TMP/debian/control"
DEPENDS=$(cd "$TMP" && dpkg-shlibdeps -O "$BIN" 2>/dev/null | sed -n 's/^shlibs:Depends=//p')
[ -n "$DEPENDS" ] || { echo "dpkg-shlibdeps found no dependencies" >&2; exit 1; }
case $DEPENDS in
  *libpappl*) echo "the package would depend on libpappl: $DEPENDS" >&2; exit 1 ;;
esac

install -d "$STAGE/DEBIAN"
SIZE=$(du -sk "$STAGE" --exclude=DEBIAN | cut -f1)
cat > "$STAGE/DEBIAN/control" <<EOF
Package: $NAME
Version: $VERSION
Architecture: $ARCH
Maintainer: Pulpyyyy <Pulpyyyy@users.noreply.github.com>
Installed-Size: $SIZE
Depends: $DEPENDS
Recommends: avahi-daemon, ca-certificates
Section: misc
Priority: optional
Homepage: https://github.com/Pulpyyyy/ricoh-sp211-printer-app
Description: IPP Everywhere printer for the Ricoh SP 211
 A Printer Application built on PAPPL: Windows, macOS, iOS, Android and
 Home Assistant print to a Ricoh SP 211 on USB without any driver, and read
 its toner level and page counter over IPP. Optionally it publishes the
 printer to Home Assistant over MQTT, with a power switch that a smart plug
 can follow. It listens on the IPP port, 631, so it must not run next to
 CUPS driving the same printer.
EOF
echo /etc/default/$NAME > "$STAGE/DEBIAN/conffiles"

cat > "$STAGE/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
# PAPPL keeps its self-signed TLS certificate (IPPS, HTTPS) where CUPS would,
# in /etc/cups/ssl; without CUPS installed the directory does not exist and
# every encrypted connection fails with "Unable to create server credentials".
if [ "$1" = configure ]; then
  install -d -m 755 /etc/cups
  install -d -m 700 /etc/cups/ssl
fi
if [ "$1" = configure ] && [ -d /run/systemd/system ]; then
  systemctl daemon-reload
  systemctl enable sp211-printer-app.service
  systemctl restart sp211-printer-app.service || true
fi
EOF
cat > "$STAGE/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = remove ] && [ -d /run/systemd/system ]; then
  systemctl disable --now sp211-printer-app.service || true
fi
EOF
cat > "$STAGE/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
# Going back to a version built on Debian's libpappl (1.3.1, as 1.0.0), which
# is in place when this script of the version replaced runs: PAPPL 1.4 saves
# the state of the queue on its line of the state file, and 1.3.1 rejects such
# a line and loses the queue. The service is stopped first, as it saves the
# file when it ends; the new version's postinst starts it again.
STATE=/var/lib/sp211-printer-app/sp211-printer-app.state
if [ "$1" = upgrade ] && [ -f "$STATE" ] &&
  grep -aq 'libpappl\.so' /usr/bin/sp211-printer-app 2>/dev/null; then
  if [ -d /run/systemd/system ]; then
    systemctl stop sp211-printer-app.service || true
  fi
  sed -i '/^<Printer /s/ state="[0-9]*"//' "$STATE"
fi
if [ -d /run/systemd/system ]; then
  systemctl daemon-reload || true
fi
if [ "$1" = purge ]; then
  rm -rf /var/lib/sp211-printer-app
fi
EOF
chmod 755 "$STAGE/DEBIAN/postinst" "$STAGE/DEBIAN/prerm" "$STAGE/DEBIAN/postrm"

dpkg-deb --root-owner-group --build "$STAGE" "$OUT"
echo "$OUT"
