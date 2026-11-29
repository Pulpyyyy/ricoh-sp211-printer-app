# SPDX-License-Identifier: GPL-2.0-or-later
#
# IPP Everywhere Printer Application for Ricoh SP 211 class GDI printers.
#
#   make            build sp211-printer-app (and the stream checker);
#                   VERSION=x.y.z sets the version it announces
#   make test       unit tests, no printer needed
#   make references rewrite the encoder test references (tests/data/README.md)
#   sudo make install
#
# Needs PAPPL (Debian/Ubuntu: libpappl-dev) and libusb-1.0 (libusb-1.0-0-dev);
# libmosquitto (libmosquitto-dev) for MQTT, optional.
# PAPPL is under Apache-2.0, so the binary is distributed under
# GPL-3.0-or-later (see NOTICE.md).
#
# To cross-compile, set CC and PKG_CONFIG to the target's tools. CPPFLAGS,
# CFLAGS and LDFLAGS are honoured. "make test" runs what it builds, so it needs
# a build for the machine it runs on.

JBIG    = third_party/jbigkit
ENCODER = src/lilo2.c $(JBIG)/jbig.c $(JBIG)/jbig_ar.c
STATUS  = src/sp211_status.c src/sp211_usb.c src/sp211_power.c src/sp211_json.c \
          src/sp211_config.c src/sp211_state.c src/sp211_track.c src/sp211_restart.c
HEADERS = src/lilo2.h src/dither_matrix.h src/sp211_status.h src/sp211_usb.h \
          src/sp211_power.h src/sp211_json.h src/sp211_app.h src/sp211_mqtt.h \
          src/sp211_config.h src/sp211_usbdev.h src/sp211_state.h src/sp211_track.h \
          src/sp211_restart.h

CFLAGS  ?= -O2 -Wall -Wextra
PKG_CONFIG ?= pkg-config

# The version the application announces over IPP and MQTT. The package build
# passes its own (packaging/build-deb.sh). make does not see a change of
# VERSION alone: run "make clean" first.
VERSION ?= 0.2
VERSION_CFLAGS = -DSP211_APP_VERSION='"$(VERSION)"'

PAPPL_CFLAGS = $(shell $(PKG_CONFIG) --cflags pappl 2>/dev/null)
PAPPL_LIBS   = $(shell $(PKG_CONFIG) --libs pappl 2>/dev/null || echo -lpappl -lcups)
USB_CFLAGS   = -DHAVE_LIBUSB $(shell $(PKG_CONFIG) --cflags libusb-1.0 2>/dev/null)
USB_LIBS     = $(shell $(PKG_CONFIG) --libs libusb-1.0 2>/dev/null || echo -lusb-1.0)
# MQTT for Home Assistant (Debian/Ubuntu: libmosquitto-dev). Left out when the
# library is missing; MQTT=no leaves it out, MQTT=yes requires it.
MQTT ?= $(shell $(PKG_CONFIG) --exists libmosquitto 2>/dev/null && echo yes || echo no)
ifeq ($(MQTT),yes)
MQTT_CFLAGS  = -DHAVE_MOSQUITTO $(shell $(PKG_CONFIG) --cflags libmosquitto 2>/dev/null)
MQTT_LIBS    = $(shell $(PKG_CONFIG) --libs libmosquitto 2>/dev/null || echo -lmosquitto)
endif

all: build/sp211-printer-app build/lilo2check

APP_SRC = src/sp211-printer-app.c src/sp211_mqtt.c src/sp211_usbdev.c

build/sp211-printer-app: $(APP_SRC) $(ENCODER) $(STATUS) $(HEADERS)
	mkdir -p build
	$(CC) $(CFLAGS) $(VERSION_CFLAGS) -Isrc -I$(JBIG) $(PAPPL_CFLAGS) $(USB_CFLAGS) \
	    $(MQTT_CFLAGS) $(CPPFLAGS) $(LDFLAGS) -o $@ \
	    $(APP_SRC) $(ENCODER) $(STATUS) \
	    $(PAPPL_LIBS) $(USB_LIBS) $(MQTT_LIBS) -lpthread

# Decodes a printer stream and reports what is on each page.
build/lilo2check: tools/lilo2check.c $(JBIG)/jbig.c $(JBIG)/jbig_ar.c
	mkdir -p build
	$(CC) $(CFLAGS) -I$(JBIG) $(CPPFLAGS) $(LDFLAGS) -o $@ tools/lilo2check.c $(JBIG)/jbig.c $(JBIG)/jbig_ar.c

# Unit tests: no printer, no PAPPL, no libusb.
build/test_status: tests/test_status.c $(STATUS) $(HEADERS)
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc $(CPPFLAGS) $(LDFLAGS) -o $@ tests/test_status.c $(STATUS)

# Regression test of the print encoder: test pages, decoded by lilo2check and
# compared with the references in tests/data/.
build/test_encoder: tests/test_encoder.c $(ENCODER) src/lilo2.h src/dither_matrix.h
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc -I$(JBIG) $(CPPFLAGS) $(LDFLAGS) -o $@ tests/test_encoder.c $(ENCODER)

# PDF filter (src/sp211_pdf.cc) rendered to images, to compare it with other
# renderers (tools/pdf_compare.sh). Not built by default; needs
# libpoppler-cpp-dev.
CXX      ?= g++
CXXFLAGS ?= -O2 -Wall -Wextra
POPPLER_CFLAGS = $(shell $(PKG_CONFIG) --cflags poppler-cpp 2>/dev/null)
POPPLER_LIBS   = $(shell $(PKG_CONFIG) --libs poppler-cpp 2>/dev/null || echo -lpoppler-cpp)
build/pdf2pgm: tools/pdf2pgm.c src/sp211_pdf.cc src/sp211_pdf.h src/sp211_config.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -std=c++17 -Isrc $(POPPLER_CFLAGS) $(CPPFLAGS) -c -o build/sp211_pdf.o src/sp211_pdf.cc
	$(CC) $(CFLAGS) -Isrc $(CPPFLAGS) $(LDFLAGS) -o $@ tools/pdf2pgm.c build/sp211_pdf.o \
	    $(POPPLER_LIBS) -lstdc++

test: build/test_status build/test_encoder build/lilo2check
	./build/test_status
	python3 tests/test_gdi_status.py
	python3 tests/test_encoder.py

# Only after an intended change of the encoder's output.
references: build/test_encoder build/lilo2check
	python3 tests/test_encoder.py --update

# Installs the Printer Application and its systemd service (not started).
PREFIX ?= /usr/local
SYSTEMD_UNITDIR ?= /etc/systemd/system
SYSCONFDIR ?= /etc
install: build/sp211-printer-app
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(SYSTEMD_UNITDIR)
	install -m 755 build/sp211-printer-app $(DESTDIR)$(PREFIX)/bin/sp211-printer-app
	install -d $(DESTDIR)$(SYSCONFDIR)/default
	[ -e $(DESTDIR)$(SYSCONFDIR)/default/sp211-printer-app ] || \
	    install -m 600 packaging/sp211-printer-app.default $(DESTDIR)$(SYSCONFDIR)/default/sp211-printer-app
	sed 's|@BINDIR@|$(PREFIX)/bin|' packaging/sp211-printer-app.service \
	    > $(DESTDIR)$(SYSTEMD_UNITDIR)/sp211-printer-app.service
	chmod 644 $(DESTDIR)$(SYSTEMD_UNITDIR)/sp211-printer-app.service

clean:
	rm -rf build

.PHONY: all test references install clean
