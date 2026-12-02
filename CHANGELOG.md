# Changelog

## Not released yet

Since 1.0.0. Nothing listed here has been tried on the printer, unless the
[Status](README.md#status) table says so.

### When updating from 1.0.0 (PAPPL 1.3.1)

- The Debian packages contain PAPPL 1.4.13, in place of Debian's `libpappl`.
- **IPv6 is a new setting, off by default**: the service keeps listening on IPv4
  only. `LISTEN_IPV6=yes` in `/etc/default/sp211-printer-app` (OpenWrt: the
  `listen_ipv6` option) adds IPv6.
- **The web interface has no password** unless you set one: open port 631 to
  your local network only, never to the Internet, and check your IPv6 firewall
  before turning IPv6 on.
- A job waiting at the update is kept but does not start by itself:
  `sudo sp211-printer-app resume -d SP211`.
- See [Updating an installation](README.md#updating-an-installation) for the
  rest, and how to go back.

### Added

- Out of paper, pages printed and the real end of a job.
- Toner save: a printer setting, and `print-quality=draft`.
- 1200x600 dpi printing, offered as 1200x1200 dpi for `print-quality=high`.
- OpenWrt package recipes (not built nor tried on a router).

### Fixed

- A job whose data did not all reach the printer is aborted.
- A queue stopped for an unreachable printer is resumed after a restart too.
- A JPEG or PNG image in several copies is no longer printed copies times
  copies.
- `black_1` rasters, which cannot be printed correctly, are no longer offered.

## 1.0.0

First release.
