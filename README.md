# ricoh-sp211-printer-app

An IPP Everywhere printer for the Ricoh SP 211 on Linux, built on
[PAPPL](https://www.msweet.org/pappl/). Windows, macOS, iOS, Android and
Home Assistant print to it and read its status without any driver.

- **Prints without Ricoh's software**: pages are converted to the printer's
  own "lilo2" stream by the encoder of
  [Creative8428/ricoh-sp211-driver](https://github.com/Creative8428/ricoh-sp211-driver).
- **Reports the printer's state over IPP**: toner level (`printer-supply`,
  `marker-levels`), toner low and empty, the printer's own page counter
  (`printer-impressions-completed`), its firmware version, "stopped"
  while the printer cannot be reached, and, during a job, out of paper and
  the job's real end (not tested on the printer yet; see
  [Out of paper and the end of a job](#out-of-paper-and-the-end-of-a-job)).
- **Saves toner** on request (not tried on paper yet): a setting of the
  printer, off by default, or the draft quality of one job; see
  [Toner save](#toner-save).
- **Publishes the printer over MQTT** (optional), for any MQTT client, with
  Home Assistant discovery: jobs, counters, misfeeds, test pages, and a
  power state that a smart plug can follow, to switch the printer on when a
  document arrives and off when it has been idle.
- **Runs as a service** on a small Linux machine with the printer on USB, for
  example a Proxmox LXC container.

Other printers of the same family (SP 210, SP 213, SP 220, SP 221) use the
same print format and may work; only the SP 211 has been tested.

CUPS is not needed. It is going this way itself: CUPS 2.4 warns that printer
drivers such as PPD files "are deprecated and will stop working in a future
version of CUPS", in favour of printer applications like this one.

## Install

### From the package (Debian 13, amd64 or arm64)

Download `sp211-printer-app_VERSION_ARCH.deb` from the
[releases](https://github.com/Pulpyyyy/ricoh-sp211-printer-app/releases)
(or, for the latest commit, from the artifacts of the "Package" workflow),
then, with the printer on USB:

```
sudo apt install ./sp211-printer-app_*.deb
sudo sp211-printer-app add -d SP211 -m ricoh_sp211 \
     -v "$(sp211-printer-app devices | grep -m1 -o 'usb://RICOH[^ ]*')"
```

`apt` installs the libraries it needs and the package starts the service. The
packages are built by GitHub Actions in a Debian 13 container, with the tests
run before packaging (`packaging/build-deb.sh`).

The packages made from now on contain PAPPL 1.4.13, linked statically, in
place of Debian's `libpappl` 1.3.1 (the release 1.0.0 uses Debian's). It is
built from the official release archive, with one change, the default host name
(`packaging/pappl/`). Debian's security updates therefore do not reach PAPPL
here: its fixes come with new versions of this package. **Not tried on the
printer.**

#### Updating an installation

```
sudo apt install ./sp211-printer-app_*.deb
```

The service restarts: not during a print job. `/etc/default/sp211-printer-app`
and `/var/lib/sp211-printer-app` are kept; the old `libpappl1t64` stays
installed until `apt autoremove`. Tested without a printer, on a simulated one,
from 1.0.0 and from a build on PAPPL 1.3.1 (`tests/test_upgrade.py`): the new
version keeps the queue, its `printer-uuid` and URIs, the settings, the job
history, a job left waiting in the spool, the TLS certificate (IPPS, HTTPS)
and the web interface. Not tried on an installation in use, nor with Windows,
macOS or phones.

**A job that was waiting at the update is kept, but does not start by itself**
(seen on the simulated printer). Once the update is done, resume the queue,
even if it does not show as stopped:

```
sudo sp211-printer-app resume -d SP211
```

In the web interface, a queue that is not stopped only offers "Pause Printing":
click it, then "Resume Printing". To drop the job instead, cancel it before.

What changes with PAPPL 1.4.13 (from its sources):

- nothing changes on the network by default: the service still listens on IPv4
  only. PAPPL 1.4 would also listen on IPv6; that is now a setting, off unless
  you turn it on (see [Network access](#network-access-ipv4-and-ipv6-on-request));
- a queue that you stopped stays stopped after a restart (see
  [Printer that cannot be reached, and restarts](#printer-that-cannot-be-reached-and-restarts));
- over IPP, `printer-uri-supported` and `uri-security-supported` give the URI
  of the connection used (`ipp` or `ipps`), no longer both;
- `sp211-printer-app devices` asks the running service. If none runs, it
  starts a private one, reached from this machine only, which stays running
  until `sp211-printer-app shutdown`.

**Going back** to a version on Debian's PAPPL (1.0.0), with
`sudo apt install --allow-downgrades ./sp211-printer-app_1.0.0_ARCH.deb`, keeps
the queue and its settings: the package replaced removes from the state file
what PAPPL 1.3.1 rejects. By another way (package removed then installed again,
or a build from source), PAPPL 1.3.1 loses the queue unless you do the same
first, with the service stopped:

```
sudo sed -i '/^<Printer /s/ state="[0-9]*"//' /var/lib/sp211-printer-app/sp211-printer-app.state
```

#### Development build

The latest packages of the `dev` branch are in the
[dev-build](https://github.com/Pulpyyyy/ricoh-sp211-printer-app/releases/tag/dev-build)
prerelease, replaced after each push to that branch once both architectures
are built and tested by GitHub Actions, the update from 1.0.0 included. They have **not been tested on the
printer**. To install or update, as root, without a GitHub account (for arm64,
replace `amd64` in the address):

```
curl -fLo /tmp/sp211.deb https://github.com/Pulpyyyy/ricoh-sp211-printer-app/releases/download/dev-build/sp211-printer-app_amd64.deb &&
apt install --allow-downgrades /tmp/sp211.deb
```

`--allow-downgrades` is needed because their version, `0.0.0~git...`, which
ends with the commit, is older for `apt` than any release. The installation
restarts the service: do not run it during a print job. A new queue is added as
above; an existing one is kept.

### From source

On Debian 13 (or Ubuntu), with the printer on USB:

```
sudo apt install build-essential libpappl-dev libusb-1.0-0-dev libmosquitto-dev avahi-daemon
make
make test
sudo make install
sudo systemctl enable --now sp211-printer-app
sudo sp211-printer-app add -d SP211 -m ricoh_sp211 \
     -v "$(sp211-printer-app devices | grep -m1 -o 'usb://RICOH[^ ]*')"
```

This builds on Debian's PAPPL 1.3.1, which stays supported and tested. To build
on the PAPPL of the packages instead, run
`sh packaging/pappl/build.sh "$PWD/build/pappl"` (the script lists the packages
it needs), then `make PKG_CONFIG_PATH="$PWD/build/pappl/lib/pkgconfig"`.

The application announces its version over IPP and MQTT: 0.2 by default, or
the one given with `make VERSION=x.y.z` (after `make clean` if it was already
built). The packages announce their own version.

The service listens on the IPP port, 631, and announces the printer on the
network (DNS-SD), so clients find "SP211" by themselves. Its data (queue,
settings) is kept in `/var/lib/sp211-printer-app`, and its web interface is
at `http://HOST:631/`. Only one program at a time may drive the printer over
USB: do not run CUPS with a queue for the same printer on that machine.

To try it next to CUPS, on another port:

```
make
build/sp211-printer-app server -o server-port=8632 -o spool-directory=DIR
build/sp211-printer-app add -d SP211 -m ricoh_sp211 -v DEVICE-URI
```

### In a Proxmox LXC container

The printer's USB device must be passed to the container. In
`/etc/pve/lxc/ID.conf` on the Proxmox host:

```
lxc.cgroup2.devices.allow: c 189:* rwm
lxc.mount.entry: /dev/bus/usb dev/bus/usb none bind,optional,create=dir
```

189 is the device number of USB devices. In an unprivileged container the
device files also need permissions that the container's root can use. This
LXC setup has **not been tested yet** (the tests ran in an existing container
that already had the printer).

### Network access: IPv4, and IPv6 on request

The service listens on port 631 on every **IPv4** address of the machine, as
the release 1.0.0 does. To listen on IPv6 too, add this line to
`/etc/default/sp211-printer-app` (the file does not list it), then run
`sudo systemctl restart sp211-printer-app`:

```
LISTEN_IPV6=yes
```

`LISTEN_IPV6=no`, or no line, means IPv4 only (`true`/`false`, `on`/`off` and
`1`/`0` are read too). On OpenWrt it is the `listen_ipv6` option of the `main`
section. A server started by hand reads the environment variable of the same
name. PAPPL's `listen-hostname` option has no effect in this application.

**The web interface asks for no password** unless you set one, and anyone who
reaches port 631 can print, change the settings and delete the printer. **Open
that port to your local network only, never to the Internet.** Check this
before you turn IPv6 on: a machine often has a public IPv6 address, which no
router translation hides, so only a firewall keeps it closed.

The local commands and the DNS-SD announcement do not depend on the setting.
With IPv6 off, the machine's name may still resolve to an IPv6 address too,
where the connection is refused; clients are expected to use IPv4 then (not
checked with a client).

### On OpenWrt

**Not tested yet.** The packages have not been built or tried on a router: all
that follows comes from reading the package recipes and the service script.
OpenWrt comes in addition to Debian and the LXC container, which do not
change.

The targets are OpenWrt 25.12 (`.apk` packages) first, then 24.10 (`.ipk`),
on these architectures; the name must be exactly the device's:

- `x86_64`;
- `aarch64_cortex-a53` (MediaTek Filogic and many recent routers),
  `aarch64_cortex-a72` (Raspberry Pi 4) and `aarch64_generic`;
- `mipsel_24kc` (MT7621).

The big-endian `mips_24kc` (ath79) is not advised: most of those devices have
too little flash and RAM.

The router needs at least (estimates, not measured):

- a USB host port, with the driver of its USB controller;
- 128 MB of RAM, 256 MB advised: print files are kept in RAM, and PAPPL
  decodes a whole JPEG or PNG image in memory;
- 4 to 6 MB free in flash, which in practice means a flash of 32 MB or more,
  or an extroot.

For a router too small for this, usbip, which shares its USB printer with a
Debian machine running this application, is a possible alternative (not
tested, so no instructions are given here).

The packages are not attached to the releases and are not in a signed feed:
[packaging/openwrt/README.md](packaging/openwrt/README.md) says how to build
them. There are three: `libcups24`, `libpappl` and `sp211-printer-app`. Copy
them to the router and install them together, with the one command that
matches its version; the other dependencies come from the official feeds
(run `apk update` or `opkg update` first):

```
# OpenWrt 25.12
apk add --allow-untrusted ./libcups24-*.apk ./libpappl-*.apk ./sp211-printer-app-*.apk

# OpenWrt 24.10
opkg install ./libcups24_*.ipk ./libpappl_*.ipk ./sp211-printer-app_*.ipk
```

The service is enabled and started at installation. With the printer on USB,
add it:

```
sp211-printer-app add -d SP211 -m ricoh_sp211 \
     -v "$(sp211-printer-app devices | grep -m1 -o 'usb://RICOH[^ ]*')"
```

The log is in the system log: `logread -e sp211-printer-app`.

**Settings.** They are in UCI, in `/etc/config/sp211-printer-app`, instead of
`/etc/default/sp211-printer-app`. Section `main` holds `server_port` (631 by
default), `log_level` (`info`) and `spool_directory`. Section `mqtt` holds
the MQTT settings, with the same names in lower case (`mqtt_host` for
`MQTT_HOST`; see [docs/MQTT.md](docs/MQTT.md#on-openwrt)):

```
uci set sp211-printer-app.mqtt.mqtt_host='192.168.1.52'
uci set sp211-printer-app.mqtt.mqtt_username='sp211'
uci set sp211-printer-app.mqtt.mqtt_password='secret'
uci commit sp211-printer-app
reload_config
```

**Flash and RAM.** The state is kept in flash, in `/etc/sp211-printer-app`:
the printer added and the MQTT power settings survive a reboot. The spool,
`/var/lib/sp211-printer-app`, is in RAM. `spool_directory` can move it to a
USB key: give a directory that you created on the key, not the key's mount
point, which also exists in flash while the key is not mounted. The service
does not start while that directory is missing. `sysupgrade` is told to keep
`/etc/sp211-printer-app/` and the TLS certificate in `/etc/cups/ssl/`.

**Network.** The application listens on every IPv4 address of the router, and
on its IPv6 addresses only if you ask (see
[Network access](#network-access-ipv4-and-ipv6-on-request)):

```
uci set sp211-printer-app.main.listen_ipv6='yes'
uci commit sp211-printer-app
reload_config
```

**The administration pages of the web interface (settings, buttons, adding and
deleting printers) are served to the network, with no password** unless you set
one. PAPPL 1.4 by itself would keep them for the router; the application opens
them, as on Debian. Anyone who reaches port 631 can use them. Two more things
apply here as on Debian: the only printers are on USB (a queue added by hand on
a `socket://` address is accepted but never prints), and with the service
stopped, `devices` or `add` start a private server that does not listen to the
network and whose queues are not the service's: add the printer with the
service running, and end a private server with `sp211-printer-app shutdown`.
None of this has been tried on a router.

The package adds no firewall rule. Clients need 631/tcp (IPP, IPPS and the web
interface) and 5353/udp (mDNS): open them **on the LAN only, never on the
WAN**. OpenWrt's default firewall configuration already accepts input from
the `lan` zone, so it needs no new rule; check that yours does not accept
these ports from the WAN.
[packaging/openwrt/README.md](packaging/openwrt/README.md#firewall) has the
rules for a LAN zone that rejects input. Keep Avahi on the LAN with this line
in the `[server]` section of `/etc/avahi/avahi-daemon.conf`, then restart
Avahi (`br-lan` is the usual name of the LAN bridge):

```
allow-interfaces=br-lan
```

Run a single mDNS responder: do not run umdns next to Avahi.

### Toner save

**Not tried on paper yet:** what the pages look like, and how much toner they
use, are to be verified on the printer.

The encoder can halve every ink value before it makes the dots, and says so
in the job header: black becomes about half of the dots, and grays are
lighter. Two things choose it:

- **the printer's setting**, off by default: the `toner-save` box on the
  "Printing Defaults" page of the web interface, the "Toner save" switch over
  MQTT and in Home Assistant, or `toner-save-default` over IPP. It is kept in
  the state file, across restarts;
- **the print quality of each job**, the standard IPP attribute
  `print-quality`, which print dialogs may show as "Quality":

| `print-quality` | Toner save |
|---|---|
| `draft` | on |
| `normal` | the printer's setting |
| `high` | off |

A job that names no quality takes the printer's default quality, "Print
Quality" on the same web page (`normal` unless you change it): set to
`draft` or `high`, it decides for such jobs whatever the box says. PAPPL
announces the three values in `print-quality-supported`. It also accepts `toner-save` (`true` or
`false`) as a job attribute, which then replaces the setting for a `normal`
job.

The choice is made when a job starts and holds for all its pages. A document
already in the printer's own format (`application/vnd.ricoh-lilo2`) is sent
unchanged.

### Resolution

**Not tried on paper yet.** The printer prints 600 lines per inch, with 600
dots per inch across, or 1200 in its 1200×600 dpi mode. The encoder makes
both, as Ricoh's driver does. The application prints each page at the
resolution of the raster it receives:

| Raster received | Printed |
|---|---|
| 600×600 dpi | 600×600 dpi |
| 1200×600 dpi | 1200×600 dpi |
| 600×300 dpi | 600×600 dpi, each line twice |
| 1200×1200 dpi | 1200×600 dpi, two lines in one (the darker of the two at each dot) |

The raster must have 600 or 1200 dots across, with 300, 600 or 1200 lines per
inch; anything else is refused. The table shows the usual cases: 600×1200 is
also accepted (printed at 600×600, two lines in one), and so is 1200×300
(printed at 1200×600, each line twice). The 600 or 1200 dots across are set
for the whole job by its first page: a later page with the other value stops
the job.

Clients are offered 600×600 dpi and 1200×1200 dpi, as one value for each
print quality (`printer-resolution-supported` and
`pwg-raster-document-resolution-supported` hold 600, 600 and 1200, with 600
there twice on purpose):

| `print-quality` | Offered | CUPS clients send | Printed, for a CUPS client |
|---|---|---|---|
| `draft` | 600×600 dpi | rendered at 600×300 dpi, received as 600×600 dpi in Apple raster (see below) | 600×600 dpi, each line twice |
| `normal` | 600×600 dpi | 600×600 dpi | 600×600 dpi |
| `high` | 1200×1200 dpi | 1200×1200 dpi | 1200×600 dpi |

- When PAPPL picks the resolution itself (a JPEG or PNG document it renders,
  sent without `printer-resolution`), it takes the "Offered" column: with
  PAPPL 1.3.1 (Debian 13) and 1.4.13 (packages, OpenWrt), the first value of the list
  for draft, the middle one for normal and the last one for high. With only
  600 and 1200 in the list, normal quality would get 1200 too.
- PAPPL builds the AirPrint resolutions (`urf-supported`) from the last two
  values of the list, so it announces `RS600-1200`: 600 and 1200 dpi, the
  same across and down.
- CUPS clients read `urf-supported` before the other two attributes
  (`ppd-cache.c` of CUPS 2.4). From `RS600-1200` they take 600 as the low
  resolution and 1200 as the high one, which gives the "CUPS clients send"
  column. Rendering draft at 600×300 is their own choice, made from the low
  value.
- That draft page does not always arrive at 600×300. The printer offers
  Apple raster (`image/urf`), which CUPS 2.4 then picks over PWG raster
  (`image/pwg-raster`). Apple raster holds a single resolution, so CUPS
  writes each line twice (`raster-stream.c`) and the application receives,
  and logs, 600×600 dpi. As PWG raster the page would arrive at 600×300 dpi,
  and the application would double the lines itself. Both print the same.
  This comes from reading the CUPS 2.4 sources; it has not been checked
  with a client.
- What AirPrint devices, Windows and other clients send for each quality with
  this list has not been checked. The tests with Windows listed under
  [Status](#status) were made when only 600×600 dpi was offered.
- The "Printing Defaults" page of the web interface lists 600 dpi twice, and
  1200 dpi. PAPPL does not use the resolution chosen there to pick the
  resolution of a job: the quality decides it.

1200×600 dpi itself is not offered, although the printer prints it: PAPPL
builds `urf-supported` from the dots across only, and it scales the JPEG and
PNG images it renders without the ratio of the two resolutions, so at
1200×600 they would come out half as wide or twice as tall. A client that
sends 1200×600 anyway has it printed as it is.

A high quality job costs more than a normal one. A page at 1200×600 dpi has
twice as many dots to halftone and compress, so encoding it takes about twice
the processor time. A 1200×1200 dpi raster also has four times as many pixels
as a 600×600 one to render or receive, and the document that holds it may be
larger in the spool, which is in RAM on OpenWrt (not measured). In the
application itself, memory grows by about 0.3 MB while a page prints (the
band being compressed, the compressor's buffers and the line buffers;
estimated, not measured). The application reads the raster line by line and
does not keep it, so this does not depend on the number of pages.

### Out of paper and the end of a job

**Not tested on the printer yet:** what follows comes from the packets
captured earlier (docs/STATUS_PROTOCOL.md), not from a job run with this
version.

While it holds a job, the printer sends a status packet every 3.5 s on its
USB status endpoint. The application reads it between the pages of a job,
every 5 s, and after the job's last byte until the printer has released the
job. It only reads: nothing is sent to the printer for this. From the packet
it gives:

- **out of paper**: `media-empty` in `printer-state-reasons` while tray 1
  has no paper, and `media-needed` while a job waits for it. The job's
  `job-state-message` then says "Out of paper: load paper in tray 1, then
  press the Start key on the printer."; the printer does not resume by
  itself;
- **the pages the printer has finished** in the job, in the job's
  `job-state-message` ("2 pages printed.") and over MQTT;
- **the real end of the job**: the job stays "processing" until the printer
  has released it, and only then becomes "completed". Jobs sent after it
  wait in the queue meanwhile, and auto power off (MQTT) waits too, since
  the printer forgets a job it holds when it loses power.

The paper state is known only from those packets: the printer reports an
empty tray once a job tries to feed a sheet, or once the tray is pulled out
while it is read. After a job, it is the last one reported; it becomes
unknown when the printer cannot be reached.

Other ends of a job:

- canceled while the printer holds it: the application stops waiting at
  once, but the printer keeps the job until its Start key is pressed or it
  is switched off (the application sends no cancel command to the printer).
  `media-empty` (and the "Problem" sensor over MQTT) then stays as the
  printer last reported it, even once paper is loaded, until the next job
  or until the printer cannot be reached;
- the printer switched off or unplugged while it holds the job: the job is
  "aborted", since the printer has lost it. The next job waiting is sent
  once the printer is switched on again: the application finds the printer
  again at the start of each job, and the job says "Waiting for the printer
  to be switched on." meanwhile;
- the job's data not all sent (the printer switched off or unplugged, or a
  USB error, while it is sent, the last few kilobytes included): the job is
  "aborted", with the message "The job could not be sent to the printer in
  full (switched off, disconnected or USB error); it may be partly printed
  or not at all.". Check the printer and send it again if needed;
- no status packet for 30 s while no packet has said that the printer holds
  the job (or no status endpoint at all): the job is "completed" once its
  data is sent, as in the versions before this one. Once a packet has said
  that the printer holds the job, silence does not end it: the job goes on
  waiting (a warning in the log), until a packet says the printer has
  released it, the printer goes away, the job is canceled, or the service
  stops.

The service stopped (`systemctl stop` or `restart`, an upgrade of the
package, `/etc/init.d/sp211-printer-app stop`) while a job is followed:

- the job is "aborted" within about two seconds, with the message "The
  service stopped before the printer had finished the job; the printer may
  still print it.". It is not printed again after the restart: the printer
  still holds it, and prints it once paper is loaded and Start pressed;
- jobs waiting behind it are not sent during the stop: the application
  stops the queue, and resumes it at the next start (a file
  `STATE-FILE.resume` next to the state file marks it), so that they are
  printed after the restart. PAPPL then waits up to 60 s before it ends, as
  it does for any job left in the queue; a service manager that kills it
  sooner leaves the jobs as PAPPL last saved them;
- a job whose data is being sent when the service stops is sent to the end
  first (half a job would be left in the printer), then aborted in the same
  way;
- a job that waits for the printer to be switched on when the service
  stops, or that PAPPL starts during the stop, is not sent at all: it is
  "aborted" with the message "Not sent: ...", and is not printed after the
  restart. Send it again. The jobs waiting behind it stay in the queue, as
  above;
- a queue stopped by hand (web interface or IPP) while a job prints is
  still "processing" until that job ends: if the service stops before, with
  jobs waiting, the application stops the queue as above, and resumes it at
  the next start.
  Stop it again after the restart if needed.

The process killed, or the power cut, while a job is processing: PAPPL may
have saved it as processing, which it would load back as a job that never
ends. At the next start, such a job is marked "aborted" (a warning in the
log): it is not printed again, since the printer may already have printed
it. Check the printer and print it again if needed. After a restart, the
application does not know that the printer may still hold a job: auto power
off (MQTT) counts again from the restart.

While the printer has no room left for a job's data, sending waits, and the
status is only read between pages: a printer that runs out of paper while
it is still taking a long job may hold the sending before it reports the
empty tray, and `media-empty` then only appears once it takes data again,
or after the last byte. Not tested on the printer.

All of this is implemented, not tested on the printer, nor on a running
service: it follows the packets captured earlier and the sources of PAPPL
1.3.1 and 1.4.13.

### Printer that cannot be reached, and restarts

After two reads in a row that cannot reach the printer, the application
stops the queue: jobs wait in it. It resumes the queue once the printer
answers again. A file `STATE-FILE.offline` next to the state file says that
the application stopped the queue, so that this also works after a restart of
the service or of the machine. For example: the printer is switched off, the
queue is stopped, the machine restarts, then the printer is switched on; the
queue is resumed, and so are the jobs waiting in it. While the printer is
still off after the restart, the queue stays stopped.

An update from a version on PAPPL 1.3.1 needs nothing more: PAPPL 1.3.1 does
not save the state of the queue, so the restart that comes with the update
loads it back idle. On PAPPL 1.4.13 (for example OpenWrt), a queue that a
version without this file stopped, and that PAPPL saved as stopped, has to be
resumed by hand once.

A job may start just as the application stops the queue. PAPPL then stops the
queue when that job ends. Until then, the application leaves the queue alone;
afterwards, it resumes it once the printer answers.

A queue that you stop (web interface or IPP) has no such file, and the
application does not resume it (except in the case of a
[service stopped while a job prints](#out-of-paper-and-the-end-of-a-job)).
What a restart keeps of your stop depends on PAPPL (from the sources of its
`v1.3.1` and `v1.4.13` tags):

- **PAPPL 1.4.13** (the Debian packages, also in the LXC container, and
  OpenWrt) saves the state of the queue, and loads it back stopped. Stopping
  the queue does not by itself make PAPPL save its state, though: if nothing
  else makes it save before the service ends, your stop is lost;
- **PAPPL 1.3.1** (a build from source on Debian 13, and the release 1.0.0)
  does not save it: after a restart, a queue that you had stopped is idle
  again. If the printer cannot be reached then, the application stops it as any
  idle queue, and resumes it when the printer answers. Stop it again after a
  restart if needed.

PAPPL does not tell the application who stopped a queue. So:

- a stop asked for (over IPP) while the application already holds the queue
  stopped changes nothing: the queue is resumed when the printer answers;
- a queue that you resume while the printer cannot be reached, with no job
  to print, is stopped again by the application within seconds;
- while the application's stop waits for a job to end, a stop that you ask
  for changes nothing either. If you resume the queue then, PAPPL shows it
  idle although the job goes on. Once another job starts, the application no
  longer holds the queue, and a later stop of yours stays. If you resume it
  and stop it again before that, the application cannot tell, and resumes the
  queue when the printer answers.

The decisions are covered by the unit tests; none of this has been tried on a
running service.

### MQTT

Set the broker in `/etc/default/sp211-printer-app` (`MQTT_HOST`, and
`MQTT_USERNAME`, `MQTT_PASSWORD` if it asks for a login) and restart the
service. The printer's state is then published on
`sp211-printer-app/NAME/state` (JSON), commands are taken on
`sp211-printer-app/NAME/set/...`, and any MQTT client can use them: Home
Assistant, Node-RED, openHAB, Jeedom, a script. Plain MQTT or MQTT over
TLS. [docs/MQTT.md](docs/MQTT.md) describes every setting, topic, field and
command.

### Home Assistant

Home Assistant's IPP integration finds the printer by itself, or can be
pointed at host `HOST`, port `631`, path `/ipp/print/SP211`. It shows:

- the printer state: idle, printing, or stopped while the printer is
  switched off or unplugged; the state sensor's `state_reason` attribute
  holds `toner-low`, `toner-empty`, `offline`, and during a job
  `media-empty` and `media-needed` (out of paper);
- the toner level ("Black Toner", percent);
- the page counter ("impressions"), the printer's own lifetime total;
- the printer's firmware first in the device's firmware field, followed by
  the versions of this application and of its libraries (PAPPL adds those).

That is all the IPP integration reads. For more, enable MQTT (above): with
MQTT discovery, the printer then also appears by itself as a device of the
MQTT integration, with:

- the current job, the pages the printer has printed of it, the jobs
  waiting, and the last job with its time and result;
- the paper state and whether the printer holds a job (out of paper: the
  "Problem" sensor turns on, and the state's message says what to do);
- the page counter and the paper misfeeds;
- buttons for the printer's test and maintenance pages;
- a "Toner save" switch, the printer's [toner save](#toner-save) setting;
- a power switch, with auto power on when a document arrives and auto power
  off after a delay; the blueprint
  [`homeassistant/blueprints/sp211_power.yaml`](homeassistant/blueprints/sp211_power.yaml)
  links it to any plug in two fields.

See [docs/MQTT.md](docs/MQTT.md). The CUPS card shows all of it on a
dashboard.

## Status

Tested on one printer: Ricoh SP 211, firmware V1.06, Debian 13. The lines
"verified" below were verified with PAPPL 1.3.1 (Debian's), and **have not been
verified again with PAPPL 1.4.13**, which the packages now contain.

| | State |
|---|---|
| Printing from Windows (IPP Class Driver, gzip over IPPS) | verified on paper |
| PWG raster and Apple raster (AirPrint) in, A4 and Letter | verified: same image bands as Ricoh's driver, byte for byte |
| Heavy page (gray, about 350 KB of printer data) | verified on paper |
| Paper size taken from the page received; copies of a raster job | verified |
| Copies of a JPEG or PNG image: PAPPL sends the page once for each copy, so the job header asks the printer for one | implemented, not tested on the printer |
| Toner level and toner low | verified: 50 % |
| Toner empty (`toner-empty` at 0 %) | not tested |
| Firmware version in `printer-firmware-string-version` | verified: V1.06 first; read at start-up |
| Queue stopped while the printer cannot be reached, resumed when it answers | verified: stopped about 30 s after the printer went off, resumed when it answered again |
| The same queue resumed after a restart of the service (see [Printer that cannot be reached, and restarts](#printer-that-cannot-be-reached-and-restarts)) | implemented, not tested on a running service |
| Page counter as `printer-impressions-completed` | verified |
| MQTT: device, jobs, counters | verified: device and entities in Home Assistant, last job, page counter, misfeeds |
| MQTT: test and maintenance pages | verified: both printed on request, printer on; waiting for a printer that is off, and switching it on: implemented, not tested on the printer yet |
| MQTT: auto power on and off through the blueprint | verified: auto power off after the delay; a job sent from Windows with the printer off switched it on and printed, 20 s after it was sent |
| Toner save: printer setting (web interface, MQTT, Home Assistant) and `print-quality=draft` | implemented, not tested on paper |
| Out of paper (`media-empty`, `media-needed`), pages printed, job completed only once the printer has released it (see [Out of paper and the end of a job](#out-of-paper-and-the-end-of-a-job)) | implemented, not tested on the printer |
| 1200×600 dpi: a page received at 1200×600 or 1200×1200 dpi is printed in the printer's 1200×600 mode | implemented, not tested on paper |
| 1200×1200 dpi offered to clients for `print-quality=high`, 600×600 dpi for draft and normal (see [Resolution](#resolution)) | implemented, not tested with clients or on paper |
| Pages received at 600×300 dpi (for example a CUPS draft sent as PWG raster) | implemented, not tested on paper |
| Manual duplex | not supported yet |
| Cover open, jams in progress | not available: the printer does not transmit them |
| PAPPL 1.4.13 in the Debian packages | tested with a simulated printer (encoder streams unchanged); not tested on the printer |
| Update from PAPPL 1.3.1 and going back (see [Updating an installation](#updating-an-installation)) | tested with a simulated printer; not tried on an installation in use |
| IPv4 only by default, IPv6 with `LISTEN_IPV6=yes` (see [Network access](#network-access-ipv4-and-ipv6-on-request)) | tested on the machine itself, with a simulated printer; not tried from another machine |
| OpenWrt 25.12 and 24.10 packages | not tested yet: neither built nor tried on a router |

### Known limits

IPv6 is off by default (`LISTEN_IPV6`, see
[Network access](#network-access-ipv4-and-ipv6-on-request)): a client that has
only IPv6 cannot reach the printer until it is turned on. The web interface has
no password unless you set one.

After an update, a job that was waiting stays until the queue is resumed (see
[Updating an installation](#updating-an-installation)).

The application has its own USB access (`src/sp211_usbdev.c`) in place of
PAPPL's, for the `usb://` device URIs, which it builds the same way. PAPPL's
keeps one libusb context for the life of the process and learns about
devices that come and go from udev; in a container those events never
arrive, so after the printer was switched off and on (it then comes back
under a new USB device number) a job waiting for it retried forever. The
application's USB access looks the devices up again at every open. It is the
only device type it offers: no network or file devices. PAPPL 1.4 adds them by
itself; the application replaces them with ones that find and open nothing (a
queue added by hand on a `socket://` address is accepted, but never prints).

Data is written to the printer in pieces of 2 KB, and the USB access never
sends a zero-length transfer. PAPPL's papplDeviceWrite() up to 1.4.12 asks for
one when given more than its 8 KB buffer while the buffer is empty; the SP 211
then keeps the job without printing it and refuses all further data until it is
switched off and on. PAPPL 1.4.13, in the Debian packages and on OpenWrt, fixes
this ([issue #434](https://github.com/michaelrsweet/pappl/issues/434)). The
application keeps its workaround: a build from source still uses Debian's
1.3.1.

PAPPL (1.3.1 and 1.4.13) processes a PWG or Apple raster document while it
receives it, even when the queue is stopped; documents of the other formats
wait in the queue. (From its sources; seen with 1.3.1 on a simulated printer.)

Only 8-bit gray rasters are offered
(`pwg-raster-document-type-supported` holds `sgray_8`), not 1-bit ones
(`black_1`). For a 1-bit page, PAPPL 1.3.1 and 1.4.13 give the application
their own 8-bit page header in place of the client's, with the packed lines
unconverted, so the application cannot read the page, nor tell that it has
1 bit. PAPPL does not check a page against the offered types: a client that
sends a 1-bit page anyway gets it misprinted instead of refused. This comes
from reading the PAPPL sources; no such page has been sent.

`printer-impressions-completed` follows the printer's own counter upwards
only: PAPPL counts the pages of a job that failed, and its API cannot lower
the value. It is then ahead of the printer by those pages.

PAPPL 1.3.1 (a build from source on Debian 13) drops the last digit of numbers
in its log, including in the application's messages; printing is not
affected.

## Tools

- `tools/ricoh_gdi_status.py`: reads the printer directly (toner, counters,
  misfeeds, paper state, the printer's job log), and can ask it to print its
  test and maintenance pages. `--json` for scripts, `--watch` to follow
  changes.
- `build/lilo2check FILE`: decodes a print stream and reports, for each
  page, its size and the share of black dots.

## Documentation

- [CHANGELOG.md](CHANGELOG.md): what changes from one version to the next.
- [tests/data/README.md](tests/data/README.md): the regression test of the
  print encoder (part of `make test`) and the end-to-end test (`make e2e`),
  and how to write their references.
- `make e2e` runs the real application against a simulated USB printer
  (`tests/fake_libusb.c`, `tests/test_e2e.py`): it checks the attributes
  announced over IPP, prints a PWG raster page and an Apple raster page, checks
  that `::1` answers only with `LISTEN_IPV6=yes`, and
  compares the bytes sent to the printer with references. It needs PAPPL,
  libusb's header and `ipptool` (`cups-ipp-utils`), no printer; `make test`
  still needs neither PAPPL nor libusb. The "Package" workflow runs it on
  amd64 and arm64, with Debian's PAPPL 1.3.1 and with the static 1.4.13 of the
  packages, then runs the update and rollback test (`tests/test_upgrade.py`).
  It shows that nothing has changed, not that the printer accepts the stream.
- [docs/STATUS_PROTOCOL.md](docs/STATUS_PROTOCOL.md): the status packet, the
  counter registers, the printer's job log, and what is known not to work,
  including the zero-length transfer above.
- [docs/MQTT.md](docs/MQTT.md): MQTT settings, topics, state fields and
  commands, the plug, and Home Assistant (discovery, entities, blueprint).
- [packaging/openwrt/README.md](packaging/openwrt/README.md): the OpenWrt
  packages, how to build them, their service and settings.

## License

GPL-2.0-or-later for the source files; the `sp211-printer-app` binary, linked
with PAPPL (Apache-2.0; statically in the Debian packages), is distributed
under GPL-3.0-or-later. The encoder
comes from
[Creative8428/ricoh-sp211-driver](https://github.com/Creative8428/ricoh-sp211-driver);
see [NOTICE.md](NOTICE.md) for the origin and license of each part.
