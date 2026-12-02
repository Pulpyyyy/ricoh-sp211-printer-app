# References of the print encoder

`make test` draws six synthetic pages (`tests/test_encoder.c`: text and
lines, gray, heavy page; A4 and Letter), encodes each of them with
`src/lilo2.c` as the application does, without and then with toner save
(`NAME-save`), then at 1200x600 dpi (`NAME-1200`: the same drawing on a sheet
twice as many dots wide), and checks the eighteen streams
(`tests/test_encoder.py`):

- `build/lilo2check` finds the stream well formed, with the right paper, size
  and number of bands;
- the job header says whether toner is saved, and the resolution;
- the share of black dots and every dot it decodes are the expected ones;
- the stream is, byte for byte, the reference one.

A page weighs from tens of kilobytes to megabytes of data, so only the
SHA-256 of each stream is kept, in `lilo2.sha256` (the format of
`sha256sum`).

The test is offline: it only writes and decodes files, and sends nothing to a
printer. A reference says that the output has not changed, not that a printer
accepts it.

## While `lilo2.sha256` does not exist

The first references have to be written on Linux. Until the file is
committed, `make test` runs all the other checks, prints a warning that the
byte-for-byte comparison is skipped, and still succeeds.

## Pending references

A line of `lilo2.sha256` may hold `pending` in place of the SHA-256:

```
pending  a4-text-1200.prn
```

A line that starts with `#` is a comment (`make references` does not keep
comments).

`pending` is for a new test page whose reference cannot be written where the
page is added (no C compiler there). `make test` makes all the other checks on
that page, then prints a warning and the line that the build gives, and does
not fail for it. Every other line is compared as usual, and a page with no line at
all fails.

No page is pending now. To write the reference of a pending page, take the
line that a build prints under "byte-for-byte comparison SKIPPED" and put it in
place of its `pending` line. A push to the `dev` branch runs the tests on
GitHub: the "Package" workflow (step "Test the build from source (PAPPL
1.3.1)", amd64 and arm64) and the "OpenWrt" workflow (step "Run the tests
under qemu" of its "test" jobs). All the jobs must print the same line. On a
Linux machine, `make references` writes it directly, as below.

A pending reference checks the dots, not the bytes: it is to be replaced
before the change goes to `main`.

## Writing the references

Do this for the first references, and again only after an intended change of
the output: a new test page, or a change to the encoder. Nothing here asks for
a print.

On Linux, with a C compiler, make and Python 3.9 or later (PAPPL and libusb
are not needed):

```
make references
make test
git add tests/data/lilo2.sha256
```

`make references` writes nothing if a page fails the other checks. Build from
a commit whose output is known to be good, and commit the file together with
the change that explains it.

Without a Linux machine, use the "Package" workflow of GitHub Actions: while
the file does not exist, the log of its step "Test the build from source
(PAPPL 1.3.1)" ends the encoder test with the lines of `lilo2.sha256`. Copy them into the
file. The amd64 and arm64 jobs must give the same lines. Once the file
exists, a changed stream fails the test, and the log shows the new SHA-256
of each page that changed.

When the test fails, the streams of the build are in `build/encoder/`.

# References of the end-to-end test

`make e2e` (`tests/test_e2e.py`) starts the real application in a temporary
folder, on a free port, with a simulated USB printer
(`tests/fake_libusb.c`) in place of libusb: nothing is sent to any real
printer. It adds the queue of that printer, checks over IPP its state and
state reasons, supplies, page counter, firmware version, resolutions, print
qualities and raster types, then sends one A6 page as PWG raster and one A5
page as Apple raster, both made by the test. Each job must end `completed`,
once the simulated printer has released it, and `build/lilo2check` must read
what it received. `e2e.sha256` holds the SHA-256 of those two streams.

One thing in a stream changes from one run to the next: the time the job was
created, 4 bytes at offset 20 of the job header (`GDIJ`). The test checks it,
then replaces it with zeros before the SHA-256.

It needs a Linux machine with a C compiler, make, Python 3.9 or later, PAPPL,
libusb's header, and `ipptool`:

```
sudo apt install build-essential pkg-config libpappl-dev libusb-1.0-0-dev cups-ipp-utils python3
make e2e
```

`PKG_CONFIG` or `PKG_CONFIG_PATH` choose the PAPPL tested. The test prints
the version the server announces, and checks that it is that of this PAPPL:
Debian's shared `libpappl`, or a static one, such as that of the package:

```
sh packaging/pappl/build.sh "$PWD/build/pappl"
make e2e PKG_CONFIG_PATH="$PWD/build/pappl/lib/pkgconfig"
```

(`packaging/pappl/build.sh` lists the Debian packages it needs; it downloads
the release archive of PAPPL.) The "Package" workflow runs the test with both,
on amd64 and arm64.

The streams must be the same with every PAPPL. `make e2e-references` rewrites
`e2e.sha256`: only after an intended change of what is sent to the printer.

The fake libusb is loaded in place of the real one, for PAPPL too. A libusb
function it does not have stops the application when it is loaded; one that is
not simulated, or a request the simulated printer does not expect (a register
other than those the application reads, a zero-length transfer), aborts it and
fails the test. A new libusb call in the application, or in a new PAPPL, has
to be added to the fake.

The test server listens on every address of the machine while it runs, and
uses neither the settings, the state nor the local socket of an installed
service. `SP211_E2E_KEEP=1` keeps its temporary folder (logs, bytes
received); the last streams are in `build/e2e/*.prn`.

# The update and rollback test

`tests/test_upgrade.py` takes an installation made by a build on PAPPL 1.3.1
over to the package's build, then back, with the same simulated printer:

```
make e2e
python3 tests/test_upgrade.py --old OLD-BINARY --new NEW-BINARY
```

The old binary is a released package's (`dpkg-deb -x`), or `build/e2e/sp211-e2e`
copied elsewhere after a `make e2e` on Debian's PAPPL. It checks that the new
one keeps the queue, its `printer-uuid` and URIs, the settings, the TLS
certificate, the web interface as a client of the network sees it, the job
history and a job left waiting in the spool; and that after the change the
package's `postrm` makes to the state file, the old one reads it all back.

As root, it writes the test certificate to `/etc/cups/ssl`, where an installed
service keeps its own: run it in a container (the "update" job of the "Package"
workflow does, after updating an installed 1.0.0 with `apt`) or a sandbox that
hides that folder. It needs an address of the machine other than `127.0.0.1`
(`--address`).
