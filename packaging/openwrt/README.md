# OpenWrt feed

An OpenWrt package feed for the Printer Application, next to the Debian
package. Debian and the LXC container install nothing from here; the build of
the Debian package only reads the PAPPL version and the SHA-256 of its archive
from `pappl/Makefile` (`packaging/pappl/build.sh`), so that both build the same
PAPPL.

**Status: not built yet.** These Makefiles have been written and read, not
run through an OpenWrt SDK. Nothing has been tried on a device. The first
target is x86_64 on OpenWrt 25.12. The workflow that builds and tests them
(see "Continuous integration") has not run yet.

| Package | Source | What it is |
|---|---|---|
| `libcups24` | CUPS 2.4.20 | `libcups.so.2` alone, with TLS (OpenSSL), no DNS-SD |
| `libpappl` (directory `pappl`) | PAPPL 1.4.13 | the framework, with OpenSSL, Avahi, libusb, JPEG and PNG |
| `sp211-printer-app` | this repository | the program, `/usr/bin/sp211-printer-app` |

Everything else comes from the official feeds: OpenSSL, zlib and libusb
(base), Avahi, Mosquitto, libjpeg-turbo and libpng (packages).

- **`libcups24`, not `libcups`.** The packages feed has a `libcups` (CUPS
  2.2.12). It is build-only, never installed on a device, and has no TLS,
  so no IPPS or HTTPS. Both install `libcups.so.2` and the `cups/` headers,
  so they must not be built in the same tree. The `CONFLICTS:=libcups` line
  of `libcups24` does not prevent it: a build-only package has no Kconfig
  symbol, so the check never fires. Nothing blocks the clash automatically:
  do not install `libcups` from the packages feed, nor any package that
  depends on it, in the tree that builds this feed.
- **Patch of `libcups24`.** CUPS 2.4.20 does not build without DNS-SD
  (`dest.c`: no member named `num_local`). `libcups24/patches/` holds the
  upstream fix, two lines in `cups/dest.c` (OpenPrinting/cups issue #1739,
  commit 23a183b). Remove it when `PKG_VERSION` moves to a release that has
  it. The file keeps the form `make package/libcups24/refresh` writes
  (`quilt refresh -p ab --no-index --no-timestamps`): the mail header and
  the diffstat of `git format-patch`, then `--- a/…` and `+++ b/…` with no
  `diff --git` or `index` line. The build job fails on any other form.
- **Sources of `sp211-printer-app`.** They are not downloaded: the package
  takes them from the repository that holds the feed, three directories
  above its Makefile. Use the feed in place, inside a clone of the
  repository. `SP211_SRC_DIR=<path>` points to another tree.
- **Version.** `PKG_VERSION` is that of the last tag (1.0.0), and it is the
  version the program announces over IPP and MQTT. A build from later
  commits still announces 1.0.0.
- **Stack size.** On musl, a thread gets 128 KiB of stack by default. The
  program is linked with `-Wl,-z,stack-size=1048576`: musl then gives 1 MiB
  to every thread created without an explicit size, PAPPL's included.
- **Service.** The package installs a procd service, which OpenWrt enables
  and starts at installation. See "Service and settings" below.

## Service and settings

Files installed by `sp211-printer-app`, besides the program (sources in
`sp211-printer-app/files/`):

| File | What it is |
|---|---|
| `/etc/init.d/sp211-printer-app` | The procd service. |
| `/etc/config/sp211-printer-app` | The settings (UCI), mode 0600. |
| `/lib/upgrade/keep.d/sp211-printer-app` | What `sysupgrade` keeps: `/etc/sp211-printer-app/` and `/etc/cups/ssl/`. |

The service runs the command line of the Debian systemd service, with two
differences:

- **State in flash.** It adds
  `-o state-file=/etc/sp211-printer-app/sp211-printer-app.state`. The
  printer added in the web interface, and `sp211-mqtt.conf` (the MQTT power
  settings, kept next to the state file), survive a reboot.
- **Spool in RAM.** The spool, `/var/lib/sp211-printer-app`, is in RAM
  (`/var` is `/tmp` on OpenWrt) and is created at each start. The
  `spool_directory` option moves it, for example to a USB key mounted from
  `/etc/config/fstab`. That directory must exist: the service does not create
  it, so that nothing is written to the flash when the key is missing. It
  then starts when the key is mounted.

At each start it also creates `/etc/cups/ssl` (mode 700), where PAPPL keeps
its TLS certificate, as the Debian package's `postinst` does. procd restarts
the program 5 s after it stops, and gives up after 5 stops in a row that come
less than an hour after a start. Its output goes to the system log:
`logread -e sp211-printer-app`.

The UCI file has two sections:

- `main`: `spool_directory`, `server_port` (default 631), `log_level`
  (default `info`) and `listen_ipv6` (`yes` to listen on IPv6 too; IPv4 only
  without it). The service passes the latter to the program as `LISTEN_IPV6`.
- `mqtt`: the settings of `/etc/default/sp211-printer-app` in the Debian
  package, with the same names in lower case (`mqtt_host` for `MQTT_HOST`).
  Each option that is set and not empty goes to the program as the
  environment variable of that name. The program's defaults apply to the
  others. The settings are described in `docs/MQTT.md`.

```sh
uci set sp211-printer-app.mqtt.mqtt_host='192.168.1.52'
uci set sp211-printer-app.mqtt.mqtt_username='sp211'
uci set sp211-printer-app.mqtt.mqtt_password='secret'
uci commit sp211-printer-app
reload_config
```

`reload_config` restarts the service if its settings changed; LuCI does
this by itself. After editing the file by hand, run
`/etc/init.d/sp211-printer-app reload`. `uci commit` rewrites the file
without its comments.

`check-settings.sh` checks that the names of the Debian file, of the procd
script and of the `mqtt` section are the same. It needs only a POSIX shell,
so it can run in CI: `sh packaging/openwrt/check-settings.sh`.

### What the network can do

None of this has been tried on a device.

- **The administration pages of the web interface are served to the network,
  with no password** unless one is set: settings, buttons, adding and deleting
  printers. PAPPL 1.4 would serve them to the device only; the program asks for
  the remote pages (`PAPPL_SOPTIONS_WEB_REMOTE`), as on Debian. Anyone who
  reaches port 631 can use them.
- **The only printers are on USB.** PAPPL's network and file device types are
  replaced by ones that find and open nothing: a queue added by hand on a
  `socket://` address is accepted, but never prints.
- **With the service stopped**, `devices` or `add` start a private server that
  does not listen to the network and stays until `sp211-printer-app shutdown`.
  Its queues are not the service's: add the printer with the service running.

### Firewall

The package adds no firewall rule. The program listens on every IPv4 address of
the device, and on its IPv6 addresses only with `listen_ipv6`. Clients need:

- **631/tcp**: IPP, IPPS and the web interface.
- **5353/udp**: mDNS (Avahi), so that clients find the printer.

Open them **on the LAN only, never on the WAN**. In OpenWrt's default
firewall configuration, the `lan` zone accepts input, so nothing has to be
added there. If the LAN zone of the device rejects input, these rules open
the two ports for it alone (not applied by the package):

```sh
uci add firewall rule
uci set firewall.@rule[-1].name='Allow-IPP-LAN'
uci set firewall.@rule[-1].src='lan'
uci set firewall.@rule[-1].proto='tcp'
uci set firewall.@rule[-1].dest_port='631'
uci set firewall.@rule[-1].target='ACCEPT'
uci add firewall rule
uci set firewall.@rule[-1].name='Allow-mDNS-LAN'
uci set firewall.@rule[-1].src='lan'
uci set firewall.@rule[-1].proto='udp'
uci set firewall.@rule[-1].dest_port='5353'
uci set firewall.@rule[-1].target='ACCEPT'
uci commit firewall
service firewall restart
```

`allow-interfaces=br-lan` in `/etc/avahi/avahi-daemon.conf` keeps Avahi on
the LAN (`br-lan` is the usual name of the LAN bridge). Run a single mDNS
responder: not umdns next to Avahi.

## Building

With the official SDK image (Docker), from the top of the repository. The
container is removed at the end, so the packages are copied to a directory
outside the repository, writable by the container's user (`buildbot`):

```sh
out=$(mktemp -d); chmod 777 "$out"
docker run --rm -v "$PWD":/src -v "$out":/out openwrt/sdk:x86_64-25.12.6 bash -c '
  set -e
  [ ! -f setup.sh ] || bash setup.sh
  sed -e "s,https://git.openwrt.org/feed/,https://github.com/openwrt/," \
      -e "s,https://git.openwrt.org/openwrt/,https://github.com/openwrt/," \
      -e "s,https://git.openwrt.org/project/,https://github.com/openwrt/," \
      feeds.conf.default > feeds.conf
  echo "src-link sp211 /src/packaging/openwrt" >> feeds.conf
  ./scripts/feeds update -a
  ./scripts/feeds install -p sp211 -f libcups24 pappl sp211-printer-app
  make defconfig
  make package/sp211-printer-app/compile V=s -j"$(nproc)"
  cp -r bin/packages/x86_64/sp211 /out/
  ls -l /out/sp211'
echo "$out/sp211"
```

In GitHub Actions, with `openwrt/gh-action-sdk`. Leave `FEED_DIR` unset:
the feed is then the whole repository, which the `sp211-printer-app`
package needs for its sources.

```yaml
- uses: actions/checkout@v4
- uses: openwrt/gh-action-sdk@v11
  env:
    ARCH: x86_64-25.12.6
    FEEDNAME: sp211
    PACKAGES: libcups24 pappl sp211-printer-app
    V: s
```

The packages are in `$out/sp211/` with Docker, and in
`${GITHUB_WORKSPACE}/bin/packages/x86_64/sp211/` with `gh-action-sdk`:
`.apk` files on 25.12, `.ipk` files on 24.10. The SDK also builds the
dependencies from the official feeds (OpenSSL, Avahi, D-Bus...), which
takes a while.

The packages are not in a signed feed. On the device, install the three
together; the other dependencies come from the official feeds:
`apk add --allow-untrusted ./libcups24-*.apk ./libpappl-*.apk ./sp211-printer-app-*.apk`
(25.12) or `opkg install ./libcups24_*.ipk ./libpappl_*.ipk ./sp211-printer-app_*.ipk`
(24.10).

## Continuous integration

The "OpenWrt" workflow (`.github/workflows/openwrt.yml`) runs on a push to
`dev` or `main`, and by hand (workflow_dispatch). It does not run the Debian
packaging, and it attaches nothing to a release. Its jobs:

- **build**: the three packages with `gh-action-sdk`, for OpenWrt 24.10.8
  and 25.12.6 on x86_64, aarch64_cortex-a53, aarch64_generic,
  aarch64_cortex-a72, mipsel_24kc and mips_24kc. One failing target does not
  stop the others. The packages of each target are an artifact of the run,
  `openwrt-<release>-<arch>`; the build logs are kept as well when a build
  fails. The action keeps the SDK's `dl/` directory inside its container, so
  the downloads are not cached between runs.
- **test**: the programs of `make test` that need neither PAPPL nor libusb
  (`test_status`, `test_encoder` and `lilo2check`), built statically with the
  musl compiler of the 25.12.6 SDK for mips_24kc (big-endian), mipsel_24kc
  and aarch64_cortex-a53, and run under qemu-user. The encoder's streams must
  match `tests/data/lilo2.sha256`, as on Debian.
- **settings**: `check-settings.sh`.

The tests run the programs in an emulator, not on a device, and no job sends
anything to a printer.

## Sources

- CUPS 2.4.20:
  <https://github.com/OpenPrinting/cups/releases/download/v2.4.20/cups-2.4.20-source.tar.gz>,
  SHA-256 `ab4d9cd7f3e58060091d2b24972223d6401675f11c49b65abf4f6ef31dea22ff`
  (the digest GitHub gives for the release file).
- PAPPL 1.4.13:
  <https://github.com/michaelrsweet/pappl/releases/download/v1.4.13/pappl-1.4.13.tar.gz>,
  SHA-256 `f8d955949dfe7f9377e65df7f280df6789d8a5c0ac3566ce346dfc2fd1cbc79e`
  (the same).
