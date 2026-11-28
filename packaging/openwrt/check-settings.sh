#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Checks that the OpenWrt service takes the same settings as the Debian one:
# the names of packaging/sp211-printer-app.default (MQTT_HOST...), the
# SETTINGS list of the procd script, and the options of the "mqtt" section of
# the UCI file in upper case must be the same three lists.
#
#   sh packaging/openwrt/check-settings.sh
#
# Needs a POSIX shell, sed, awk, sort and diff only. Exits 1 and shows the
# differences when the lists do not match.

set -eu

top=$(cd "$(dirname "$0")/../.." && pwd)
default=$top/packaging/sp211-printer-app.default
files=$top/packaging/openwrt/sp211-printer-app/files
init=$files/sp211-printer-app.init
config=$files/sp211-printer-app.config

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# NAME=value lines, commented out or not.
sed -n 's/^#\{0,1\}\([A-Z][A-Z0-9_]*\)=.*/\1/p' "$default" | sort -u > "$tmp/default"

# The words of SETTINGS="...", which may span several lines.
awk '
  /^SETTINGS="/ { on = 1; sub(/^SETTINGS="/, "") }
  on { line = $0; if (sub(/".*/, "", line)) on = 0; n = split(line, w); for (i = 1; i <= n; i++) print w[i] }
' "$init" | sort -u > "$tmp/init"

# Options of the "mqtt" section, commented out or not, in upper case.
awk '
  /^config[ \t]/ { mqtt = ($3 == "\047mqtt\047" || $3 == "mqtt" || $3 == "\"mqtt\"") ; next }
  mqtt && /^[ \t]*#?[ \t]*option[ \t]/ {
    sub(/^[ \t]*#?[ \t]*option[ \t]+/, ""); sub(/[ \t].*/, ""); print toupper($0)
  }
' "$config" | sort -u > "$tmp/uci"

[ -s "$tmp/default" ] || { echo "no setting found in $default" >&2; exit 1; }

status=0
for list in init uci; do
  if ! diff -u "$tmp/default" "$tmp/$list" > "$tmp/diff"; then
    case $list in
      init) echo "SETTINGS in $init differs from $default:" ;;
      uci) echo "the mqtt section of $config differs from $default:" ;;
    esac
    sed '1,2d' "$tmp/diff"
    status=1
  fi
done
[ "$status" = 0 ] && echo "OpenWrt settings match $default ($(wc -l < "$tmp/default" | tr -d ' ') names)."
exit "$status"
