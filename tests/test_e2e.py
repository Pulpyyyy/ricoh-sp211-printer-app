#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""End-to-end test: the real application against a simulated USB printer.

"make e2e" builds the application linked to tests/fake_libusb.c in place of
libusb, then runs this script. It starts "server" in a temporary folder, adds
the queue of the simulated printer, checks the attributes the printer
announces over IPP (ipptool), then prints one page as PWG raster and one as
Apple raster. The bytes received by the simulated printer must be those whose
SHA-256 is in tests/data/e2e.sha256, and lilo2check must read them.

It needs PAPPL, ipptool (Debian: cups-ipp-utils) and Python 3.9 or later.
It does not show that the printer accepts the stream, only that it has not
changed.

    make e2e              check
    make e2e-references   write tests/data/e2e.sha256 (tests/data/README.md)

SP211_E2E_KEEP=1 keeps the temporary folder.
"""
import argparse
import ctypes
import hashlib
import http.client
import os
import plistlib
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

TOP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(TOP, "build", "e2e")
APP = os.path.join(BUILD, "sp211-e2e")  # its name gives PAPPL's socket its own
FAKE_USB = os.path.join(BUILD, "libusb-1.0.so.0")
LILO2CHECK = os.path.join(TOP, "build", "lilo2check")
REFERENCES = os.path.join(TOP, "tests", "data", "e2e.sha256")

PRINTER = "SP211"
DEADLINE = 600  # seconds for the whole test
# the simulated printer (tests/fake_libusb.c)
TONER = 8
PAGES = 1234

# name -> document format, then width and height of the raster at 600 dpi
JOBS = {
    "pwg-a6": ("image/pwg-raster", 2480, 3496),
    "urf-a5": ("image/urf", 3496, 4961),
}


class Failure(Exception):
    pass


def check(condition, message):
    if not condition:
        raise Failure(message)


def read(path):
    try:
        with open(path, "rb") as f:
            return f.read()
    except FileNotFoundError:
        return b""


# ---- the rasters ---------------------------------------------------------

def raster_line(width, height, y):
    """One line of the test page, 8-bit gray, 255 is paper. Integers only."""
    line = bytearray(b"\xff" * width)
    if y < height // 8:  # a gray ramp in 32 steps
        for step in range(32):
            a, b = step * width // 32, (step + 1) * width // 32
            line[a:b] = bytes([step * 255 // 31]) * (b - a)
    elif y < height // 2:  # blocks that look like lines of text
        row, inside = divmod(y, 96)
        if inside < 40:
            x = 150 + (row % 5) * 17
            n = 0
            while x + 60 < width - 150:
                w = 24 + (row * 7 + n * 13) % 36
                line[x:x + w] = bytes(w)
                x += w + 16
                n += 1
    elif y < height * 3 // 4:  # fine pattern, so that a shifted line shows
        period = 3 + (y // 64) % 6
        line = bytearray((b"\x00" + b"\xff" * (period - 1)) * (width // period + 1))
        del line[width:]
        shift = y % period
        line = line[shift:] + line[:shift]
    else:  # a slanted band
        a = 150 + (y - height * 3 // 4) % (width // 2)
        line[a:a + width // 4] = b"\x40" * (width // 4)
    return bytes(line)


def compress_line(line):
    """The run-length coding of one line, shared by PWG and Apple raster."""
    out = bytearray()
    i, n = 0, len(line)
    while i < n:
        run = 1
        while run < 128 and i + run < n and line[i + run] == line[i]:
            run += 1
        if run > 1 or i + 1 == n:
            out += bytes([run - 1, line[i]])
            i += run
            continue
        end = i + 1
        while end < n and end - i < 128 and (end + 1 == n or line[end] != line[end + 1]):
            end += 1
        if end - i == 1:
            out += bytes([0, line[i]])
        else:
            out += bytes([257 - (end - i)]) + line[i:end]
        i = end
    return bytes(out)


def compress_page(width, height):
    out = bytearray()
    previous, repeat = raster_line(width, height, 0), 1
    for y in range(1, height + 1):
        line = raster_line(width, height, y) if y < height else None
        if line == previous and repeat < 256:
            repeat += 1
            continue
        out += bytes([repeat - 1]) + compress_line(previous)
        previous, repeat = line, 1
    return bytes(out)


def pwg_raster(width, height):
    """A one page PWG raster file: sync word, 1796-byte header, lines."""
    header = bytearray(1796)
    header[0:9] = b"PwgRaster"

    def put(offset, *values):
        struct.pack_into(f">{len(values)}I", header, offset, *values)

    put(276, 600, 600)                                    # HWResolution
    put(340, 1)                                           # NumCopies
    put(352, width * 72 // 600, height * 72 // 600)       # PageSize, points
    put(372, width, height)                               # cupsWidth, Height
    put(384, 8, 8, width, 0, 18)  # bits per color and pixel, bytes, chunked, sGray
    put(420, 1)                                           # cupsNumColors
    put(452, 1)                                           # TotalPageCount
    return b"RaS2" + bytes(header) + compress_page(width, height)


def apple_raster(width, height):
    """A one page Apple raster (URF) file."""
    page = struct.pack(">BBBB8xIII8x", 8, 0, 1, 4, width, height, 600)
    return b"UNIRAST\0" + struct.pack(">I", 1) + page + compress_page(width, height)


# ---- processes -------------------------------------------------------------

def die_with_parent():
    ctypes.CDLL(None).prctl(1, signal.SIGKILL)  # PR_SET_PDEATHSIG


class Run:
    """The folders, the environment and the server of one test."""

    def __init__(self, libdir, pappl_version=""):
        self.app_path = APP
        self.pappl_version = pappl_version
        self.dir = tempfile.mkdtemp(prefix="sp211-e2e-")
        self.usb = os.path.join(self.dir, "usb")
        self.spool = os.path.join(self.dir, "spool")
        self.log = os.path.join(self.dir, "server.log")
        self.output = os.path.join(self.dir, "server.out")
        for path in (self.usb, self.spool, os.path.join(self.dir, "home")):
            os.mkdir(path)
        self.libdir = libdir
        # Built from nothing: no MQTT_* variable, no setting of the user's.
        self.env = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
            "HOME": os.path.join(self.dir, "home"),
            "TMPDIR": self.dir,
            "TZ": "UTC",
            "LC_ALL": "C.UTF-8",
            "LD_LIBRARY_PATH": ":".join(p for p in (BUILD, libdir) if p),
            "LD_BIND_NOW": "1",  # a libusb function missing in the fake: stop
            "SP211_FAKE_USB_DIR": self.usb,
            # no D-Bus, so that the test's queue is not announced by Avahi
            "DBUS_SYSTEM_BUS_ADDRESS": "unix:path=" + os.path.join(self.dir, "no-dbus"),
        }
        self.socket = self.socket_path()
        self.port = None
        self.server = None

    def socket_path(self):
        """PAPPL's local socket: fixed for root, in TMPDIR otherwise."""
        name = os.path.basename(self.app_path)
        return (f"/run/{name}.sock" if os.getuid() == 0
                else os.path.join(self.dir, f"{name}{os.getuid()}.sock"))

    def state_options(self):
        return ["-o", f"state-file={os.path.join(self.dir, 'printer.state')}"]

    def app(self, *args):
        result = subprocess.run([self.app_path, *args], env=self.env, cwd=self.dir, timeout=60,
                                capture_output=True, text=True)
        check(result.returncode == 0,
              f"{' '.join(args)}: exit status {result.returncode}\n{result.stdout}{result.stderr}")
        return result.stdout

    def socket_answers(self):
        with socket.socket(socket.AF_UNIX) as s:
            s.settimeout(2)
            try:
                s.connect(self.socket)
            except OSError:
                return False
        return True

    def start(self):
        # "add" starts a server of its own when none answers on the socket:
        # none must be there before, and ours must be there afterwards
        check(not self.socket_answers(), f"another test is running ({self.socket})")
        if self.port is None:
            while self.port in (None, 631):
                with socket.socket() as s:
                    s.bind(("", 0))
                    self.port = s.getsockname()[1]
        with open(self.output, "ab") as out:
            self.server = subprocess.Popen(
                [self.app_path, "server", "-o", f"server-port={self.port}",
                 "-o", f"spool-directory={self.spool}", *self.state_options(),
                 "-o", f"log-file={self.log}", "-o", "log-level=info"],
                env=self.env, cwd=self.dir, stdin=subprocess.DEVNULL, stdout=out,
                stderr=out, start_new_session=True, preexec_fn=die_with_parent)

        def ready():
            check(self.server.poll() is None,
                  f"the server ended with status {self.server.returncode}")
            if not self.socket_answers():
                return False
            try:
                socket.create_connection(("127.0.0.1", self.port), 2).close()
            except OSError:
                return False
            return True

        wait_for(ready, 30, "the server does not answer")

    def stop(self, seconds=30):
        if self.server is None or self.server.poll() is not None:
            return
        self.server.send_signal(signal.SIGTERM)
        try:
            self.server.wait(seconds)
        except subprocess.TimeoutExpired:
            raise Failure(f"the server did not stop within {seconds} s of SIGTERM") from None

    def kill(self):
        if self.server is not None:
            try:
                os.killpg(self.server.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            self.server.wait(30)

    def mapped(self):
        with open(f"/proc/{self.server.pid}/maps", encoding="utf-8") as f:
            return {line.split(None, 5)[5].strip() for line in f if line.count("/")}

    def server_header(self):
        """The Server header, which names the PAPPL the server is made of."""
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        try:
            connection.request("GET", "/")
            return connection.getresponse().getheader("Server", "")
        finally:
            connection.close()

    def check_libraries(self):
        """The server runs with the fake libusb alone, and the PAPPL asked for:
        the shared library of --libdir, or the static one when that folder has
        no libpappl.so."""
        mapped = self.mapped()
        usb = sorted(p for p in mapped if "libusb" in os.path.basename(p))
        check(usb == [os.path.realpath(FAKE_USB)], f"libusb loaded: {usb}")
        pappl = sorted(p for p in mapped if os.path.basename(p).startswith("libpappl"))
        if self.libdir and not os.path.exists(os.path.join(self.libdir, "libpappl.so")):
            check(not pappl, f"a static build loads {pappl}")
            where = "static libpappl"
        else:
            check(len(pappl) == 1, f"libpappl loaded: {pappl}")
            if self.libdir:
                check(os.path.dirname(pappl[0]) == os.path.realpath(self.libdir),
                      f"libpappl loaded from {pappl[0]}, not from {self.libdir}")
            where = pappl[0]
        header = self.server_header()
        if self.pappl_version:
            check(f"PAPPL/{self.pappl_version} " in header,
                  f"Server header '{header}', not PAPPL {self.pappl_version}")
        print(f"e2e: {header}; {where}, fake libusb only")

    def violations(self):
        return read(os.path.join(self.usb, "violations.log")).decode(errors="replace")

    def events(self):
        return read(os.path.join(self.usb, "usb.log")).decode(errors="replace").splitlines()

    def received(self):
        return read(os.path.join(self.usb, "out.bin"))

    def diagnose(self):
        print(f"--- violations:\n{self.violations()}", file=sys.stderr)
        for title, path in (("server output", self.output), ("server log", self.log),
                            ("usb events", os.path.join(self.usb, "usb.log"))):
            lines = read(path).decode(errors="replace").splitlines()
            print(f"--- {title}, last lines:", *lines[-40:], sep="\n", file=sys.stderr)


def wait_for(test, seconds, message):
    deadline = time.monotonic() + seconds
    while True:
        result = test()
        if result:
            return result
        check(time.monotonic() < deadline, f"{message} (after {seconds} s)")
        time.sleep(0.5)


# ---- IPP --------------------------------------------------------------------

def ipp(run, operation, attributes="", filename=None, scheme="ipp", host="127.0.0.1"):
    """One IPP request with ipptool; returns the response's attributes."""
    request = os.path.join(run.dir, "request.test")
    with open(request, "w", encoding="utf-8") as f:
        f.write(f"""{{
  OPERATION {operation}
  GROUP operation-attributes-tag
  ATTR charset attributes-charset utf-8
  ATTR naturalLanguage attributes-natural-language en
  ATTR uri printer-uri $uri
  ATTR name requesting-user-name e2e
  {attributes}
  {"FILE $filename" if filename else ""}
  STATUS successful-ok
}}
""")
    command = ["ipptool", "-X", "-T", "30"]
    if filename:
        command += ["-f", filename]
    command += [f"{scheme}://{host}:{run.port}/ipp/print/{PRINTER}", request]
    result = subprocess.run(command, env=run.env, timeout=90, capture_output=True)
    try:
        test = plistlib.loads(result.stdout)["Tests"][0]
    except Exception:
        raise Failure(f"{operation}: ipptool says\n{result.stdout.decode(errors='replace')}"
                      f"{result.stderr.decode(errors='replace')}") from None
    check(result.returncode == 0 and test.get("Successful"),
          f"{operation} failed: {test.get('StatusCode')} {test.get('Errors')}")
    merged = {}
    for group in test["ResponseAttributes"]:
        merged.update(group)
    return merged


def values(attributes, name):
    """The values of an attribute as a list, text for octet strings."""
    check(name in attributes, f"the printer does not announce {name}")
    value = attributes[name]
    value = value if isinstance(value, list) else [value]
    return [v.decode() if isinstance(v, bytes) else v for v in value]


def has_ipv6_loopback():
    try:
        with socket.socket(socket.AF_INET6) as s:
            s.bind(("::1", 0))
    except OSError:
        return False
    return True


def connects(host, port):
    try:
        socket.create_connection((host, port), 5).close()
    except OSError:
        return False
    return True


def check_listeners(run, ipv6):
    """The server answers on its local socket and on IPv4, and on IPv6 only
    if asked to."""
    check(run.socket_answers(), "no answer on the local socket")
    check(connects("127.0.0.1", run.port), "127.0.0.1: connection refused")
    if not has_ipv6_loopback():
        print("e2e: no ::1 on this machine: IPv6 listening NOT checked")
        return
    check(connects("::1", run.port) == ipv6,
          f"::1: connection {'refused' if ipv6 else 'accepted'}")
    print(f"e2e: 127.0.0.1 accepted, ::1 {'accepted' if ipv6 else 'refused'}")


def check_printer(run):
    def state():
        a = ipp(run, "Get-Printer-Attributes")
        # idle, and the status read from the printer
        ready = a.get("printer-state") == 3 and a.get("printer-impressions-completed") == PAGES
        return a if ready else None

    a = wait_for(state, 30, f"the printer is not idle with {PAGES} impressions")
    failures = []

    def expect(name, want, got=None):
        got = values(a, name) if got is None else got
        if got != want:
            failures.append(f"{name}: {got}, expected {want}")

    expect("printer-state", [3])
    expect("printer-state-reasons", ["toner-low"])
    expect("printer-impressions-completed", [PAGES])
    supply = values(a, "printer-supply")
    expect("printer-supply count", [1], [len(supply)])
    for part in ("type=tonerCartridge", f"level={TONER}", "colorantname=black"):
        if part + ";" not in supply[0]:
            failures.append(f"printer-supply: {supply[0]} lacks {part}")
    expect("printer-supply-description", ["Black Toner"])
    expect("marker-levels", [TONER])
    expect("marker-names", ["Black Toner"])
    expect("printer-firmware-string-version", ["V1.06"],
           values(a, "printer-firmware-string-version")[:1])
    for name in ("printer-resolution-supported", "pwg-raster-document-resolution-supported"):
        got = [(r["xres"], r["yres"], r["units"]) if isinstance(r, dict) else r
               for r in values(a, name)]
        expect(name, [(n, n, "dpi") for n in (600, 600, 1200)], got)
    urf = values(a, "urf-supported")
    for keyword in ("W8", "RS600-1200"):
        if keyword not in urf:
            failures.append(f"urf-supported: {urf} lacks {keyword}")
    expect("print-quality-supported", [3, 4, 5])
    expect("pwg-raster-document-type-supported", ["sgray_8"])
    formats = values(a, "document-format-supported")
    for format_ in ("image/pwg-raster", "image/urf"):
        if format_ not in formats:
            failures.append(f"document-format-supported: {formats} lacks {format_}")
    check(not failures, "printer attributes:\n  " + "\n  ".join(failures))
    print("e2e: printer attributes as expected")


def print_job(run, name, started):
    """Prints one page; returns the SHA-256 of what the printer received."""
    format_, width, height = JOBS[name]
    document = os.path.join(run.dir, name)
    make = pwg_raster if format_ == "image/pwg-raster" else apple_raster
    with open(document, "wb") as f:
        f.write(make(width, height))

    before, events = len(run.received()), len(run.events())
    job = ipp(run, "Print-Job",
              f"ATTR name job-name e2e-{name}\n  ATTR mimeMediaType document-format {format_}",
              document)["job-id"]

    def ended():
        check(run.server.poll() is None, "the server ended during the job")
        a = ipp(run, "Get-Job-Attributes", f"ATTR integer job-id {job}")
        return a if a["job-state"] >= 7 else None

    a = wait_for(ended, 180, f"job {name} does not end")
    check(a["job-state"] == 9, f"job {name}: state {a['job-state']}, not completed "
          f"({a.get('job-state-reasons')} {a.get('job-state-message')})")
    new = run.events()[events:]
    check("status packet: held 1" in new and "status packet: held 0" in new,
          f"job {name}: the status packets were not read to the release: {new}")

    stream = run.received()[before:]
    path = os.path.join(BUILD, name + ".prn")
    with open(path, "wb") as f:
        f.write(stream)
    result = subprocess.run([LILO2CHECK, path], capture_output=True, text=True, timeout=60)
    check(result.returncode == 0 and "1 page(s), stream is well formed" in result.stdout,
          f"lilo2check rejects the stream of {name} ({len(stream)} bytes):\n{result.stdout}")
    print(f"e2e: {name}: completed, {len(stream)} bytes; {result.stdout.splitlines()[0]}")

    # The only bytes that change from one run to the next: the time the job was
    # created, 4 bytes big-endian at offset 20 of the job header (GDIJ). It is
    # checked, then zeroed before the SHA-256. Title, user name and the rest of
    # the header are set by the test or by the page.
    check(stream[:4] == b"GDIJ", f"{name}: the stream does not start with GDIJ")
    created = struct.unpack_from(">I", stream, 20)[0]
    check(started - 5 <= created <= time.time() + 5,
          f"{name}: creation time {created} in the job header")
    return hashlib.sha256(stream[:20] + bytes(4) + stream[24:]).hexdigest()


# ---- the test ---------------------------------------------------------------

def test(run):
    started = int(time.time())
    run.start()
    # before anything else uses a device: no real libusb
    run.check_libraries()
    # LISTEN_IPV6 is not set: IPv4 alone
    check_listeners(run, False)
    # PAPPL 1.4 asks the running server for its devices; 1.3 lists them itself
    devices = [d for d in run.app("devices").split() if d.startswith("usb://")]
    check(len(devices) == 1 and devices[0].startswith("usb://RICOH")
          and devices[0].endswith("?serial=E2E0000001"), f"devices: {devices}")
    uri = devices[0]
    print(f"e2e: simulated printer {uri}")

    run.app("add", "-d", PRINTER, "-m", "ricoh_sp211", "-v", uri)
    # The firmware version list is set when the saved printer is loaded (see
    # system_cb()), so it shows after a restart.
    run.stop()
    run.start()
    check_printer(run)

    digests = {name: print_job(run, name, started) for name in JOBS}
    wait_for(lambda: ipp(run, "Get-Printer-Attributes")["printer-state"] == 3, 30,
             "the printer is not idle after the jobs")
    run.stop()
    check(run.server.returncode == 0, f"the server ended with status {run.server.returncode}")

    for value, ipv6 in (("yes", True), ("no", False)):
        run.env["LISTEN_IPV6"] = value
        run.start()
        print(f"e2e: LISTEN_IPV6={value}")
        check_listeners(run, ipv6)
        if ipv6 and has_ipv6_loopback():
            ipp(run, "Get-Printer-Attributes", host="[::1]")
        run.stop()
    del run.env["LISTEN_IPV6"]

    # With no server running, PAPPL 1.4 starts one of its own to list the
    # devices, which stays: the command's output must still end (app() waits
    # for it, a minute at most).
    check(uri in run.app("devices").split(), "devices, with no server running")
    if run.socket_answers():
        run.app("shutdown")
        wait_for(lambda: not run.socket_answers(), 90, "the private server does not stop")
    return digests


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--libdir", default="", help="folder of the libpappl to test with")
    parser.add_argument("--pappl-version", default="", help="version of that PAPPL")
    parser.add_argument("--update", action="store_true",
                        help="write the references instead of checking them")
    args = parser.parse_args()
    sys.stdout.reconfigure(line_buffering=True)

    for tool in (APP, FAKE_USB, LILO2CHECK):
        if not os.path.exists(tool):
            sys.exit(f"{tool} is missing: run this through \"make e2e\"")
    if not shutil.which("ipptool"):
        sys.exit("ipptool is missing (Debian: apt install cups-ipp-utils)")

    def interrupted(signum, frame):
        raise Failure(f"stopped by signal {signum} (the whole test has {DEADLINE} s)")

    for signum in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP, signal.SIGALRM):
        signal.signal(signum, interrupted)
    signal.alarm(DEADLINE)

    run = Run(args.libdir, args.pappl_version)
    status = 1
    try:
        digests = test(run)
        check(not run.violations(), f"fake libusb: {run.violations()}")
        check(not any(e.startswith("internal page") for e in run.events()),
              "the printer was asked to print a page of its own")
        check(len(run.received()) == sum(os.path.getsize(os.path.join(BUILD, n + ".prn"))
                                         for n in JOBS),
              "the printer received bytes outside the jobs")
        lines = "".join(f"{digests[n]}  {n}.prn\n" for n in JOBS)
        if args.update:
            with open(REFERENCES, "w", encoding="ascii", newline="\n") as f:
                f.write(lines)
            print(f"e2e: references written to {os.path.relpath(REFERENCES, TOP)}")
        else:
            references = read(REFERENCES).decode("ascii")
            check(references == lines,
                  f"the streams differ from {os.path.relpath(REFERENCES, TOP)}\n"
                  f"reference:\n{references}this build (build/e2e/*.prn):\n{lines}")
            print(f"e2e: {len(JOBS)} streams match the references, 0 failures")
        status = 0
    except (Failure, subprocess.TimeoutExpired, KeyError, OSError) as e:
        print(f"FAIL e2e: {type(e).__name__}: {e}", file=sys.stderr)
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
            print(f"e2e: files kept in {run.dir}")
        else:
            shutil.rmtree(run.dir, ignore_errors=True)
    return status


if __name__ == "__main__":
    sys.exit(main())
