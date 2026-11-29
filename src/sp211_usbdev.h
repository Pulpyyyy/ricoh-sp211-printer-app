/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * sp211_usbdev - the "usb" device scheme of this application, in place of
 * PAPPL's own.
 *
 * PAPPL's USB code keeps one libusb context for the whole life of the
 * process, and relies on udev events to learn about devices that come and
 * go. In a container (LXC) those events never arrive: once the printer has
 * been switched off and on again, it reappears under a new device number
 * that PAPPL never sees, and a job waiting for it retries forever. This
 * scheme opens a new libusb context for every list and every open, so it
 * always sees the devices as they are now, and finds the printer again at
 * the start of a job when it went away since the device was opened
 * (sp211_usbdev_reopen()).
 *
 * Device URIs are built exactly as PAPPL builds them
 * (usb://MAKE/MODEL?serial=SERIAL, from the IEEE 1284 device ID and the USB
 * strings), so printers added before keep working. It never sends a
 * zero-length transfer (see docs/STATUS_PROTOCOL.md).
 */
#ifndef SP211_USBDEV_H
#define SP211_USBDEV_H

#include <pappl/pappl.h>

/* Registers the scheme. Must run before anything lists or opens a device:
 * PAPPL keeps the first scheme registered under a name, and registers its
 * own schemes only when none exists yet (so "file", "socket" and "dnssd"
 * devices are not available in this application, which drives USB printers
 * only). Does nothing when built without libusb. */
void sp211_usbdev_register(void);

/* PAPPL keeps a device open from one job to the next while jobs wait in the
 * queue (it closes it only once the queue is empty). A printer switched off
 * and on again in between is a new USB device: the old one is gone, and every
 * write to it fails. Call this at the start of each job, before anything is
 * sent, never in the middle of one: it checks that the printer is still
 * there (a GET_DEVICE_ID request, as PAPPL sends to read the device ID) and,
 * once it is gone, finds it again by its URI and puts the new handle in
 * place. It first drops what PAPPL's write buffer still holds from an earlier
 * job that could not be sent in full (a failed write leaves it there), so
 * that it never goes to the printer ahead of this job: nothing of it is sent.
 * Returns true when the device can be used, false while the printer
 * cannot be found (switched off, unplugged): call again later. Always true
 * when built without libusb. */
bool sp211_usbdev_reopen(pappl_device_t *device);

/* At the end of a job's data: flushes PAPPL's write buffer, then tells whether
 * everything written since sp211_usbdev_reopen() reached the printer, which
 * papplDeviceFlush() alone does not (src/sp211_send.h). That covers the
 * flushes PAPPL makes on its own, before a read or to make room. Always true
 * when built without libusb, which cannot know. */
bool sp211_usbdev_flush(pappl_device_t *device);

#endif
