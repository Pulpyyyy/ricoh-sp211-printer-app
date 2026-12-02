# Origin of the code and licenses

The source files are distributed under the GNU General Public License,
version 2 or (at your option) any later version; see `LICENSE`. The
`sp211-printer-app` binary is distributed under version 3 or later (see
below).

| Files | Origin | License |
|---|---|---|
| `src/lilo2.c`, `src/lilo2.h`, `src/dither_matrix.h` | copied unchanged from [Creative8428/ricoh-sp211-driver](https://github.com/Creative8428/ricoh-sp211-driver), © 2026 Alexandru Hrisca | GPL-2.0-or-later |
| `third_party/jbigkit/` | JBIG-KIT 2.2 by Markus Kuhn, as found in the same repository. `jbig.c` carries one change made there (marked `RICOH_FLUSH`, dated and described in its header); the other files are unmodified. | GPL-2.0-or-later (`third_party/jbigkit/COPYING`) |
| `src/sp211-printer-app.c`, `src/sp211_*.c`, `src/sp211_*.h`, `homeassistant/`, `tools/`, `tests/`, `docs/`, `packaging/`, `Makefile` | written for this project | GPL-2.0-or-later |
| `src/sp211-printer-app.c`: paper sizes, media types, margins | taken from the PPD of the same repository, © 2026 Alexandru Hrisca | GPL-2.0-or-later |

Libraries linked at build time and not included in this repository: PAPPL
(Apache-2.0), libcups (Apache-2.0 with an exception that permits linking with
GPL-2.0 software), libusb (LGPL-2.1-or-later) and, for MQTT, libmosquitto
(dual licensed EPL-2.0 or EDL-1.0; the Eclipse Distribution License 1.0 is the
BSD 3-clause license, compatible with the GNU GPL, and is the one relied on
here).

## PAPPL in the Debian package

The binary of the Debian package contains PAPPL: version 1.4.13, linked
statically, © 2020-2026 Michael R Sweet, © 2007-2019 Apple Inc.,
© 1997-2007 Easy Software Products, under the Apache License 2.0 with the
exceptions of its `NOTICE` file. It is built by `packaging/pappl/build.sh`
from the release archive
<https://github.com/michaelrsweet/pappl/releases/download/v1.4.13/pappl-1.4.13.tar.gz>
(its SHA-256 is `PKG_HASH` in `packaging/openwrt/pappl/Makefile`), changed by
`packaging/pappl/hostname.patch` in one function: the default host name. The
package holds PAPPL's `LICENSE` and `NOTICE` and the patch, as
`PAPPL-LICENSE`, `PAPPL-NOTICE` and `PAPPL-hostname.patch` in
`/usr/share/doc/sp211-printer-app/`. The shared libraries that PAPPL uses
(libcups, libavahi, GnuTLS, libjpeg-turbo, libpng, libusb, PAM, zlib) are
Debian's; the package depends on them.

A build from source links the PAPPL of the machine (Debian's `libpappl`), and
the OpenWrt packages build PAPPL as a separate shared library.

## The binary

`src/sp211-printer-app.c` is linked with PAPPL, whose Apache License 2.0 has
no such exception. The Apache License 2.0 is compatible with version 3 of the GNU GPL
only, so the `sp211-printer-app` binary is distributed under
GPL-3.0-or-later; see `LICENSE.GPL-3`. Every source file keeps its own
license, which allows version 3.

No code or file from Ricoh is included. The status protocol described in
`docs/STATUS_PROTOCOL.md` was worked out for interoperability, from USB
traffic observed on a printer and from the behaviour of Ricoh's software.

RICOH is a trademark of Ricoh Company, Ltd. This project is not affiliated
with or endorsed by Ricoh.
