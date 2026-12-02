#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Update and rollback test of an installation, against a simulated USB printer.

    python3 tests/test_upgrade.py --old BINARY --new BINARY [--address IP]

OLD is a build on PAPPL 1.3.1 (a released package, or "make" with Debian's
libpappl-dev), NEW the build of the package (static PAPPL 1.4). "make e2e"
must have run before: its fake libusb and lilo2check are used.

OLD runs first and makes an installation as the service does (spool directory,
state file in it): the queue, its settings, a completed job, a job left waiting
in a paused queue, and the TLS certificate. NEW must then take it over: same
printer-uuid, URIs, settings, certificate and web interface, and the waiting
job printed. At last OLD runs again on what NEW saved (rollback), once as it is
and once after the change that the package's postrm script makes to the state
file (packaging/build-deb.sh), which must keep the queue and its settings.

--address is an address of this machine that is not a loopback one, to ask the
server as a client of the network does; it is found by itself where there is a
default route.

As root, the TLS certificate is written where the service keeps it,
/etc/cups/ssl: run it in a container or a sandbox, not next to an installed
service.

The test cuts the servers off D-Bus, so that they are named after the machine
and their queue is not announced. --avahi leaves them the system's Avahi, which
names them as an installed service: only where announcing a test queue is
harmless, such as a sandbox with its own D-Bus and Avahi.
"""
import argparse
import hashlib
import http.client
import os
import re
import shutil
import signal
import socket
import ssl
import struct
import sys
import time
import urllib.parse

import test_e2e as e2e
from test_e2e import Failure, check, ipp, wait_for

APP_NAME = "sp211-upg"  # gives the test server a local socket of its own
DEADLINE = 900
SPOOLED = os.path.join(e2e.BUILD, "pwg-a6.prn")  # written by "make e2e"
LOCATION = "upgrade test room"
# Attributes that an update must keep, as a client of the network gets them
KEPT = ("printer-uuid", "printer-name", "printer-location", "printer-more-info",
        "printer-device-id", "toner-save-default", "print-quality-default",
        "media-default", "media-ready", "printer-resolution-default",
        "copies-default", "sides-default")


class Installation(e2e.Run):
    """The folders of one installation, run by one binary or another."""

    def __init__(self, binaries, address, avahi=False):
        super().__init__("")
        if avahi:
            del self.env["DBUS_SYSTEM_BUS_ADDRESS"]
        self.address = address
        self.binaries = {}
        for name, source in binaries.items():
            folder = os.path.join(self.dir, name)
            os.mkdir(folder)
            self.binaries[name] = os.path.join(folder, APP_NAME)
            shutil.copy(source, self.binaries[name])
            os.chmod(self.binaries[name], 0o755)
        self.state = os.path.join(self.spool, "sp211-printer-app.state")

    def socket_path(self):
        return (f"/run/{APP_NAME}.sock" if os.getuid() == 0
                else os.path.join(self.dir, f"{APP_NAME}{os.getuid()}.sock"))

    def state_options(self):
        return []  # as the service: the state file is in the spool directory

    def run_binary(self, name):
        self.app_path = self.binaries[name]
        self.start()
        usb = sorted(p for p in self.mapped() if "libusb" in os.path.basename(p))
        check(usb == [os.path.realpath(e2e.FAKE_USB)], f"libusb loaded: {usb}")
        print(f"upgrade: {name} started: {self.server_header()}")
        # no setting: IPv4 alone, before and after the update
        e2e.check_listeners(self, False)


def attributes(run):
    """What a client of the network sees of the printer."""
    got, uris = {}, set()
    for scheme in ("ipp", "ipps"):
        a = ipp(run, "Get-Printer-Attributes", scheme=scheme, host=run.address)
        value = a.get("printer-uri-supported", [])
        uris.update(value if isinstance(value, list) else [value])
        if scheme == "ipp":
            got = {name: a[name] for name in KEPT if name in a}
    got["printer-uri-supported"] = sorted(uris)
    return got


def certificate(run, name):
    """SHA-256 of the certificate the server gives, asked as NAME or by address."""
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.check_hostname = False
    context.verify_mode = ssl.CERT_NONE
    with socket.create_connection((run.address, run.port), 20) as s:
        with context.wrap_socket(s, server_hostname=name) as tls:
            return hashlib.sha256(tls.getpeercert(True)).hexdigest()


def certificates(run):
    host = socket.gethostname().split(".")[0] + ".local"
    return {"by address": certificate(run, None), "by name": certificate(run, host)}


def page(run, path):
    connection = http.client.HTTPConnection(run.address, run.port, timeout=20)
    try:
        connection.request("GET", path)
        response = connection.getresponse()
        return response.status, response.read().decode(errors="replace")
    finally:
        connection.close()


def web(run, paths=None):
    """The web interface as the network sees it: for each page reached from the
    home page, its status and the targets of its forms."""
    todo, seen = list(paths or ["/", "/SP211"]), {}
    while todo:
        path = todo.pop(0)
        if path in seen:
            continue
        status, text = page(run, path)
        actions = set(re.findall(r'<form[^>]* action="(/[^"?]*)', text))
        seen[path] = (status, actions)
        if paths is None:
            for target in re.findall(r'(?:href|action)="(/[^"?#]*)', text):
                if not re.search(r"\.(css|png|svg|ico|strings|log)$", target):
                    todo.append(target)
        check(len(seen) < 60, f"web interface: too many pages: {sorted(seen)}")
    return seen


def web_location(run, location):
    """Changes the printer's location with the web interface, as a client of
    the network does (Set-Printer-Attributes of PAPPL 1.3.1 ignores it)."""
    status, text = page(run, "/SP211/config")
    token = re.search(r'name="session" value="([0-9a-f]+)"', text)
    check(status == 200 and token, f"web interface: no configuration form ({status})")
    connection = http.client.HTTPConnection(run.address, run.port, timeout=20)
    try:
        connection.request("POST", "/SP211/config",
                           urllib.parse.urlencode({"session": token[1], "location": location}),
                           {"Content-Type": "application/x-www-form-urlencoded"})
        status = connection.getresponse().status
    finally:
        connection.close()
    got = ipp(run, "Get-Printer-Attributes")["printer-location"]
    check(status == 200 and got == location,
          f"web interface: the location is not changed ({status}): '{got}'")


def job_attributes(run, job):
    return ipp(run, "Get-Job-Attributes", f"ATTR integer job-id {job}")


def submit(run, name):
    document = os.path.join(run.dir, name)
    format_, width, height = e2e.JOBS[name]
    make = e2e.pwg_raster if format_ == "image/pwg-raster" else e2e.apple_raster
    with open(document, "wb") as f:
        f.write(make(width, height))
    return ipp(run, "Print-Job",
               f"ATTR name job-name e2e-{name}\n  ATTR mimeMediaType document-format {format_}",
               document)["job-id"]


def submit_printer_stream(run):
    """Sends a stream already in the printer's format, which PAPPL keeps in
    the spool (a raster may be processed while it is received)."""
    return ipp(run, "Print-Job",
               """ATTR name job-name spooled
  ATTR mimeMediaType document-format application/vnd.ricoh-lilo2""",
               SPOOLED)["job-id"]


def completed(run, job, seconds=180):
    def ended():
        a = job_attributes(run, job)
        return a if a["job-state"] >= 7 else None

    a = wait_for(ended, seconds, f"job {job} does not end")
    check(a["job-state"] == 9, f"job {job}: state {a['job-state']}, not completed")


def settings(run, toner_save, quality):
    ipp(run, "Set-Printer-Attributes",
        f"""GROUP printer-attributes-tag
  ATTR enum print-quality-default {quality}"""
        + (f"\n  ATTR boolean toner-save-default {toner_save}" if toner_save else ""))


def idle(run):
    wait_for(lambda: ipp(run, "Get-Printer-Attributes")["printer-state"] == 3, 60,
             "the printer is not idle")


def differences(before, after):
    return [f"{name}: {before.get(name)!r} -> {after.get(name)!r}"
            for name in sorted(set(before) | set(after)) if before.get(name) != after.get(name)]


def system_uuid(run):
    with open(run.state, encoding="utf-8", errors="replace") as f:
        return [line.strip() for line in f if line.startswith("UUID ")]


def rollback_command():
    """The change that the postrm script of the package makes (build-deb.sh)."""
    with open(os.path.join(e2e.TOP, "packaging", "build-deb.sh"), encoding="utf-8") as f:
        found = re.findall(r"""^\s*sed -i '(/\^<Printer /[^']*)' "\$STATE"$""", f.read(), re.M)
    check(len(found) == 1, f"the postrm change of build-deb.sh is not found: {found}")
    return found[0]


def same_installation(run, what, before, certs, pages):
    # a setting that the old version did not have appears with its default
    now = attributes(run)
    changed = differences(before, {name: now[name] for name in now if name in before})
    check(not changed, f"{what}: the printer changed:\n  " + "\n  ".join(changed))
    after = certificates(run)
    check(after == certs, f"{what}: other TLS certificate: {certs} -> {after}")
    now = web(run, list(pages))
    lost = [f"{path}: {status} {sorted(forms)} -> {now[path][0]} {sorted(now[path][1])}"
            for path, (status, forms) in pages.items()
            if now[path][0] != status or not forms <= now[path][1]]
    check(not lost, f"{what}: web interface:\n  " + "\n  ".join(lost))


def test(run):
    started = int(time.time())

    # ---- the installation, made by the old version
    run.run_binary("old")
    uri = [d for d in run.app("devices").split() if d.startswith("usb://")]
    check(len(uri) == 1, f"devices: {uri}")
    run.app("add", "-d", e2e.PRINTER, "-m", "ricoh_sp211", "-v", uri[0])
    idle(run)
    toner_save = "toner-save-default" in ipp(run, "Get-Printer-Attributes")
    settings(run, "true" if toner_save else None, 5)
    web_location(run, LOCATION)
    first = submit(run, "urf-a5")
    completed(run, first)
    idle(run)
    run.stop()
    run.run_binary("old")  # what is compared is what a restart loads
    idle(run)
    before = attributes(run)
    check(before.get("printer-location") == LOCATION
          and before.get("print-quality-default") == 5, f"settings not taken: {before}")
    certs = certificates(run)
    pages = web(run)
    check(any(forms for _, forms in pages.values()), f"no form in the web interface: {pages}")
    ipp(run, "Pause-Printer")
    size = len(run.received())
    waiting = submit_printer_stream(run)
    time.sleep(3)
    check(job_attributes(run, waiting)["job-state"] < 5 and len(run.received()) == size,
          "the job does not wait")
    run.stop(90)  # PAPPL 1.3.1 waits up to 60 s for a job left in the queue
    uuid = system_uuid(run)
    print(f"upgrade: old installation: {before['printer-uuid']}, "
          f"{', '.join(before['printer-uri-supported'])}, toner save "
          f"{before.get('toner-save-default', 'not offered')}, {len(pages)} web pages")

    # ---- taken over by the new version
    run.run_binary("new")
    wait_for(lambda: ipp(run, "Get-Printer-Attributes").get("printer-impressions-completed", 0)
             >= e2e.PAGES, 30, "the printer is not read")
    same_installation(run, "update", before, certs, pages)
    web_location(run, "changed after the update")
    web_location(run, LOCATION)
    check(system_uuid(run) == uuid, f"system UUID: {uuid} -> {system_uuid(run)}")
    check(job_attributes(run, first)["job-state"] == 9, "the job history is lost")
    state = ipp(run, "Get-Printer-Attributes")["printer-state"]
    with open(SPOOLED, "rb") as f:
        spooled = f.read()
    # Not asked with Get-Job-Attributes: for a job it loads from the spool,
    # PAPPL (1.3.1 and 1.4.13) gives some attributes twice, which ipptool
    # refuses.
    def sent():
        return len(run.received()) >= size + len(spooled)

    try:
        wait_for(sent, 20, "")
        print(f"upgrade: the waiting job was printed by itself (queue state {state})")
    except Failure:
        # the command that README.md gives
        print(f"upgrade: the waiting job waits (queue state {state}): resume -d {e2e.PRINTER}")
        run.app("resume", "-d", e2e.PRINTER)
        wait_for(sent, 180, "the waiting job is not printed")
    check(run.received()[size:] == spooled, "the spooled job did not reach the printer as it was")
    idle(run)
    # The same page gives the same bytes as in the end-to-end test.
    settings(run, "false" if toner_save else None, 4)
    size = len(run.received())
    completed(run, submit(run, "pwg-a6"))
    stream = run.received()[size:]
    check(stream[:4] == b"GDIJ", "no GDIJ stream")
    created = struct.unpack_from(">I", stream, 20)[0]
    check(started - 5 <= created <= time.time() + 5, f"creation time {created}")
    digest = hashlib.sha256(stream[:20] + bytes(4) + stream[24:]).hexdigest()
    with open(e2e.REFERENCES, encoding="ascii") as f:
        reference = dict(reversed(line.split()) for line in f)["pwg-a6.prn"]
    check(digest == reference, f"pwg-a6: {digest}, reference {reference}")
    settings(run, "true" if toner_save else None, 5)
    idle(run)
    run.stop()
    run.run_binary("new")
    idle(run)
    same_installation(run, "update, after a restart", before, certs, pages)
    print("upgrade: queue, UUID, URIs, settings, certificate, web interface and jobs kept")
    run.stop()

    # ---- rollback to the old version
    saved = os.path.join(run.dir, "spool.new")
    shutil.copytree(run.spool, saved)
    run.run_binary("old")
    try:
        ipp(run, "Get-Printer-Attributes")
        print("rollback: as saved by the new version: the queue is there")
    except Failure:
        print("rollback: as saved by the new version: the queue is LOST by the old one")
    run.stop(90)
    shutil.rmtree(run.spool)
    shutil.copytree(saved, run.spool)

    program = rollback_command()
    e2e.subprocess.run(["sed", "-i", program, run.state], check=True)
    run.run_binary("old")
    idle(run)
    same_installation(run, "rollback", before, certs, pages)
    check(system_uuid(run) == uuid, f"rollback: system UUID {system_uuid(run)}")
    completed(run, submit(run, "urf-a5"))
    run.stop()
    print("rollback: after the postrm change, queue, UUID, URIs, settings, certificate and "
          "web interface kept, and a job printed")


def default_address():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        try:
            s.connect(("192.0.2.1", 9))  # nothing is sent
        except OSError:
            return ""
        return s.getsockname()[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--old", required=True, help="binary built on PAPPL 1.3.1")
    parser.add_argument("--new", required=True, help="binary of the package")
    parser.add_argument("--address", default=default_address(),
                        help="a non loopback address of this machine")
    parser.add_argument("--avahi", action="store_true",
                        help="use the system's Avahi (a sandbox only)")
    args = parser.parse_args()
    sys.stdout.reconfigure(line_buffering=True)
    for tool in (e2e.FAKE_USB, e2e.LILO2CHECK, SPOOLED, args.old, args.new):
        if not os.path.exists(tool):
            sys.exit(f"{tool} is missing (run \"make e2e\" first)")
    if not args.address or args.address.startswith("127."):
        sys.exit("no non loopback address: give one with --address")
    if os.getuid() == 0:
        os.makedirs("/etc/cups/ssl", mode=0o700, exist_ok=True)

    def interrupted(signum, frame):
        raise Failure(f"stopped by signal {signum} (the whole test has {DEADLINE} s)")

    for signum in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP, signal.SIGALRM):
        signal.signal(signum, interrupted)
    signal.alarm(DEADLINE)

    run = Installation({"old": args.old, "new": args.new}, args.address, args.avahi)
    status = 1
    try:
        test(run)
        check(not run.violations(), f"fake libusb: {run.violations()}")
        print("upgrade test: 0 failures")
        status = 0
    except (Failure, e2e.subprocess.TimeoutExpired, KeyError, OSError) as e:
        print(f"FAIL upgrade: {type(e).__name__}: {e}", file=sys.stderr)
        run.diagnose()
    finally:
        signal.alarm(0)
        run.kill()
        if run.socket.startswith("/run/") and not run.socket_answers():
            try:
                os.unlink(run.socket)
            except FileNotFoundError:
                pass
        if os.environ.get("SP211_E2E_KEEP"):
            print(f"upgrade: files kept in {run.dir}")
        else:
            shutil.rmtree(run.dir, ignore_errors=True)
    return status


if __name__ == "__main__":
    sys.exit(main())
