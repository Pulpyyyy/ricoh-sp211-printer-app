# OpenWrt feed

An OpenWrt package feed for the Printer Application, next to the Debian
package. Debian and the LXC container do not use anything here.

**Status: not built yet.** These Makefiles have been written and read, not
run through an OpenWrt SDK. Nothing has been tried on a device. The first
target is x86_64 on OpenWrt 25.12.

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
- **Not in the package yet:** the procd service, the UCI configuration and
  `/etc/cups/ssl`. Installing the package starts nothing.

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

## Sources

- CUPS 2.4.20:
  <https://github.com/OpenPrinting/cups/releases/download/v2.4.20/cups-2.4.20-source.tar.gz>,
  SHA-256 `ab4d9cd7f3e58060091d2b24972223d6401675f11c49b65abf4f6ef31dea22ff`
  (the digest GitHub gives for the release file).
- PAPPL 1.4.13:
  <https://github.com/michaelrsweet/pappl/releases/download/v1.4.13/pappl-1.4.13.tar.gz>,
  SHA-256 `f8d955949dfe7f9377e65df7f280df6789d8a5c0ac3566ce346dfc2fd1cbc79e`
  (the same).
