/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A fake libusb-1.0 with one simulated Ricoh SP 211, for tests/test_e2e.py.
 * Never part of the application that is installed.
 *
 * "make e2e" builds it as a shared library with the soname of the real one,
 * libusb-1.0.so.0, and the test puts its folder first in LD_LIBRARY_PATH. The
 * real libusb is then not loaded at all, neither for the application nor for
 * libpappl, which is linked to it too: no call can reach it. A function that
 * this file does not have stops the program when it is loaded (LD_BIND_NOW).
 * A function that is not simulated (those PAPPL's own USB code uses), or a
 * call that the simulated printer does not expect, writes a line in
 * violations.log and aborts.
 *
 * The printer answers as docs/STATUS_PROTOCOL.md says: descriptors of
 * 05ca:0450 with a printer class interface, GET_DEVICE_ID, the counter
 * registers, and GDIR status packets on the bulk IN endpoint. Registers other
 * than the three the application reads, 0x2B included, and zero-length bulk
 * transfers are violations.
 *
 * Environment: SP211_FAKE_USB_DIR, an existing folder, receives
 *   out.bin         every byte written to the bulk OUT endpoint
 *   usb.log         the events that the test checks
 *   violations.log  absent unless something went wrong
 */
#include <libusb.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define VENDOR 0x05ca
#define PRODUCT 0x0450
#define SERIAL "E2E0000001"
#define DEVICE_ID "MFG:RICOH ;CMD:PDL,PCL,PJL;MODEL:SP 211;CLS:PRINTER;SN:" SERIAL ";"
#define FIRMWARE "V1.06"
#define TONER_PERCENT 8 /* below the 10 % of "toner-low" */
#define PAGE_COUNTER 1234
#define MISFEEDS 6
#define EP_OUT 0x03
#define EP_IN 0x83
/* status packets that still say "job held" once a job's last byte arrived */
#define HELD_AFTER_END 2

struct libusb_device {
  libusb_context *ctx;
};
struct libusb_context {
  int handles;         /* open handles, none when the context is closed */
  libusb_device device; /* the printer, as seen by this context */
};
struct libusb_device_handle {
  libusb_context *ctx;
  int claimed;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static libusb_device_handle *claimer; /* the handle that holds the interface */

/* the simulated printer */
static unsigned page_counter = PAGE_COUNTER;
static unsigned char *job; /* the data of the job being received */
static size_t job_len, job_cap;
static int held_reads;     /* packets left that say the finished job is held */
static unsigned job_pages; /* pages of that job */
static int prepared = -1;  /* the register asked for with request 0x60 */
static int polls;          /* reads of it so far */

static const char *folder(void) {
  const char *dir = getenv("SP211_FAKE_USB_DIR");
  if (!dir || !*dir) {
    fputs("fake libusb: SP211_FAKE_USB_DIR is not set\n", stderr);
    abort();
  }
  return dir;
}

static void append(const char *name, const void *data, size_t n) {
  char path[1024];
  snprintf(path, sizeof path, "%s/%s", folder(), name);
  FILE *f = fopen(path, "ab");
  if (!f || fwrite(data, 1, n, f) != n || fclose(f)) {
    fprintf(stderr, "fake libusb: cannot write %s\n", path);
    abort();
  }
}

static void note(const char *name, const char *format, va_list ap) {
  char line[512];
  int n = vsnprintf(line, sizeof line - 1, format, ap);
  if (n < 0) n = 0;
  if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
  line[n++] = '\n';
  append(name, line, (size_t)n);
}

static void event(const char *format, ...) {
  va_list ap;
  va_start(ap, format);
  note("usb.log", format, ap);
  va_end(ap);
}

static _Noreturn void violation(const char *format, ...) {
  va_list ap;
  va_start(ap, format);
  note("violations.log", format, ap);
  va_end(ap);
  fputs("fake libusb: violation, see violations.log\n", stderr);
  abort();
}

static void check_handle(const libusb_device_handle *h, const char *call) {
  if (!h || !h->ctx) violation("%s: no open handle", call);
}

static void check_device(const libusb_device *dev, const char *call) {
  if (!dev || !dev->ctx || dev != &dev->ctx->device) violation("%s: unknown device", call);
}

static void put_le32(unsigned char *p, unsigned v) {
  p[0] = v & 255;
  p[1] = (v >> 8) & 255;
  p[2] = (v >> 16) & 255;
  p[3] = (v >> 24) & 255;
}

/* ---- context, devices, descriptors ---------------------------------------- */

int LIBUSB_CALL libusb_init(libusb_context **ctx) {
  folder();
  if (!ctx) violation("libusb_init(NULL): PAPPL's own USB code is in use");
  *ctx = calloc(1, sizeof **ctx);
  if (!*ctx) return LIBUSB_ERROR_NO_MEM;
  (*ctx)->device.ctx = *ctx;
  return 0;
}

void LIBUSB_CALL libusb_exit(libusb_context *ctx) {
  if (!ctx) violation("libusb_exit(NULL)");
  if (ctx->handles) violation("libusb_exit() with %d handles open", ctx->handles);
  free(ctx);
}

ssize_t LIBUSB_CALL libusb_get_device_list(libusb_context *ctx, libusb_device ***list) {
  if (!ctx) violation("libusb_get_device_list() without a context");
  *list = calloc(2, sizeof **list);
  if (!*list) return LIBUSB_ERROR_NO_MEM;
  (*list)[0] = &ctx->device;
  return 1;
}

void LIBUSB_CALL libusb_free_device_list(libusb_device **list, int unref_devices) {
  (void)unref_devices;
  free(list);
}

int LIBUSB_CALL libusb_get_device_descriptor(libusb_device *dev,
                                             struct libusb_device_descriptor *desc) {
  check_device(dev, "libusb_get_device_descriptor");
  memset(desc, 0, sizeof *desc);
  desc->bLength = LIBUSB_DT_DEVICE_SIZE;
  desc->bDescriptorType = LIBUSB_DT_DEVICE;
  desc->bcdUSB = 0x0200;
  desc->bMaxPacketSize0 = 64;
  desc->idVendor = VENDOR;
  desc->idProduct = PRODUCT;
  desc->iManufacturer = 1;
  desc->iProduct = 2;
  desc->iSerialNumber = 3;
  desc->bNumConfigurations = 1;
  return 0;
}

static const struct libusb_endpoint_descriptor endpoints[] = {
    {.bLength = 7, .bDescriptorType = LIBUSB_DT_ENDPOINT, .bEndpointAddress = EP_OUT,
     .bmAttributes = LIBUSB_TRANSFER_TYPE_BULK, .wMaxPacketSize = 512},
    {.bLength = 7, .bDescriptorType = LIBUSB_DT_ENDPOINT, .bEndpointAddress = EP_IN,
     .bmAttributes = LIBUSB_TRANSFER_TYPE_BULK, .wMaxPacketSize = 512},
};
static const struct libusb_interface_descriptor altsetting = {
    .bLength = 9, .bDescriptorType = LIBUSB_DT_INTERFACE, .bNumEndpoints = 2,
    .bInterfaceClass = LIBUSB_CLASS_PRINTER, .bInterfaceSubClass = 1,
    .bInterfaceProtocol = 2, .endpoint = endpoints};
static const struct libusb_interface usb_interface = {&altsetting, 1};

static int config(libusb_device *dev, struct libusb_config_descriptor **out) {
  check_device(dev, "configuration descriptor");
  struct libusb_config_descriptor *c = calloc(1, sizeof *c);
  if (!c) return LIBUSB_ERROR_NO_MEM;
  c->bLength = 9;
  c->bDescriptorType = LIBUSB_DT_CONFIG;
  c->bNumInterfaces = 1;
  c->bConfigurationValue = 1;
  c->interface = &usb_interface;
  *out = c;
  return 0;
}

int LIBUSB_CALL libusb_get_config_descriptor(libusb_device *dev, uint8_t index,
                                             struct libusb_config_descriptor **out) {
  return index ? LIBUSB_ERROR_NOT_FOUND : config(dev, out);
}

int LIBUSB_CALL libusb_get_active_config_descriptor(libusb_device *dev,
                                                    struct libusb_config_descriptor **out) {
  return config(dev, out);
}

void LIBUSB_CALL libusb_free_config_descriptor(struct libusb_config_descriptor *c) { free(c); }

/* ---- one open handle ------------------------------------------------------ */

int LIBUSB_CALL libusb_open(libusb_device *dev, libusb_device_handle **h) {
  check_device(dev, "libusb_open");
  *h = calloc(1, sizeof **h);
  if (!*h) return LIBUSB_ERROR_NO_MEM;
  (*h)->ctx = dev->ctx;
  dev->ctx->handles++; /* a context is used by one thread only */
  return 0;
}

void LIBUSB_CALL libusb_close(libusb_device_handle *h) {
  check_handle(h, "libusb_close");
  pthread_mutex_lock(&lock);
  if (claimer == h) claimer = NULL; /* the kernel releases it too */
  pthread_mutex_unlock(&lock);
  h->ctx->handles--;
  h->ctx = NULL;
  free(h);
}

int LIBUSB_CALL libusb_get_string_descriptor_ascii(libusb_device_handle *h, uint8_t index,
                                                   unsigned char *data, int length) {
  check_handle(h, "libusb_get_string_descriptor_ascii");
  const char *s = index == 1 ? "RICOH" : index == 2 ? "SP 211" : index == 3 ? SERIAL : NULL;
  if (!s || length <= (int)strlen(s)) violation("string descriptor %d, length %d", index, length);
  strcpy((char *)data, s);
  return (int)strlen(s);
}

int LIBUSB_CALL libusb_set_auto_detach_kernel_driver(libusb_device_handle *h, int enable) {
  check_handle(h, "libusb_set_auto_detach_kernel_driver");
  (void)enable;
  return 0;
}

int LIBUSB_CALL libusb_get_configuration(libusb_device_handle *h, int *value) {
  check_handle(h, "libusb_get_configuration");
  *value = 1;
  return 0;
}

int LIBUSB_CALL libusb_set_configuration(libusb_device_handle *h, int value) {
  check_handle(h, "libusb_set_configuration");
  if (value != 1) violation("libusb_set_configuration(%d)", value);
  return 0;
}

int LIBUSB_CALL libusb_claim_interface(libusb_device_handle *h, int iface) {
  check_handle(h, "libusb_claim_interface");
  if (iface != 0) violation("libusb_claim_interface(%d)", iface);
  pthread_mutex_lock(&lock);
  int result = claimer && claimer != h ? LIBUSB_ERROR_BUSY : 0;
  if (!result) {
    claimer = h;
    h->claimed = 1;
  }
  pthread_mutex_unlock(&lock);
  return result;
}

int LIBUSB_CALL libusb_release_interface(libusb_device_handle *h, int iface) {
  check_handle(h, "libusb_release_interface");
  if (iface != 0 || !h->claimed) violation("release of interface %d, not claimed", iface);
  pthread_mutex_lock(&lock);
  if (claimer == h) claimer = NULL;
  h->claimed = 0;
  pthread_mutex_unlock(&lock);
  return 0;
}

int LIBUSB_CALL libusb_set_interface_alt_setting(libusb_device_handle *h, int iface, int alt) {
  check_handle(h, "libusb_set_interface_alt_setting");
  if (iface != 0 || alt != 0 || !h->claimed) violation("alternate setting %d of %d", alt, iface);
  return 0;
}

/* ---- control requests ------------------------------------------------------ */

/* A "GDIL" register (docs/STATUS_PROTOCOL.md); called with the lock held. */
static void fill_register(int index, unsigned char *reg) {
  memset(reg, 0, 64);
  memcpy(reg, "GDIL", 4);
  reg[4] = (unsigned char)index;
  if (index == 0x01) {
    reg[5] = TONER_PERCENT;
    memcpy(reg + 0x18, FIRMWARE, strlen(FIRMWARE));
    put_le32(reg + 0x2c, page_counter);
  } else if (index == 0x03) {
    put_le32(reg + 0x3c, page_counter);
  } else { /* 0x27 */
    put_le32(reg + 0x18, MISFEEDS);
    put_le32(reg + 0x1c, MISFEEDS);
  }
}

int LIBUSB_CALL libusb_control_transfer(libusb_device_handle *h, uint8_t type, uint8_t request,
                                        uint16_t value, uint16_t index, unsigned char *data,
                                        uint16_t length, unsigned int timeout) {
  (void)timeout;
  check_handle(h, "libusb_control_transfer");

  if (type == 0xa1 && request == 0 && value == 0 && index == 0) { /* GET_DEVICE_ID */
    size_t n = strlen(DEVICE_ID) + 2;
    if (length < n) violation("GET_DEVICE_ID into %d bytes", length);
    data[0] = (unsigned char)(n >> 8);
    data[1] = (unsigned char)(n & 255);
    memcpy(data + 2, DEVICE_ID, n - 2);
    return (int)n;
  }

  if (type == 0xc0 && (request == 0x60 || request == 0x61) && index == 0) {
    if (value != 0x01 && value != 0x03 && value != 0x27) violation("register 0x%02x read", value);
    pthread_mutex_lock(&lock);
    if (request == 0x60) { /* prepare: echoes the number */
      if (length != 2) violation("prepare with %d bytes", length);
      prepared = value;
      polls = 0;
      data[0] = value & 255;
      data[1] = value >> 8;
    } else { /* read: zeros until the reply is ready */
      if (length != 64 || prepared != value) violation("read of 0x%02x not prepared", value);
      if (polls++ == 0)
        memset(data, 0, length);
      else
        fill_register(value, data);
    }
    pthread_mutex_unlock(&lock);
    return length;
  }

  if (type == 0x41 && request == 0x62 && value == 0xff00 && index == 0) {
    event("internal page request, %d bytes", length); /* nothing asks for one */
    return length;
  }

  violation("control transfer type 0x%02x request 0x%02x value 0x%04x index 0x%04x", type, request,
            value, index);
}

/* ---- bulk transfers -------------------------------------------------------- */

static unsigned count_pages(void) {
  static const unsigned char header[8] = {'G', 'D', 'I', 'P', 0, 0, 0, 64};
  unsigned pages = 0;
  for (size_t i = 0; i + sizeof header <= job_len; i++)
    if (!memcmp(job + i, header, sizeof header)) pages++;
  return pages;
}

/* Data of a job; it ends with "JIDG". Called with the lock held. */
static void receive(const unsigned char *data, size_t n) {
  append("out.bin", data, n);
  if (job_len + n > job_cap) {
    job_cap = (job_len + n) * 2;
    job = realloc(job, job_cap);
    if (!job) violation("out of memory");
  }
  memcpy(job + job_len, data, n);
  job_len += n;
  if (job_len >= 4 && !memcmp(job + job_len - 4, "JIDG", 4)) {
    job_pages = count_pages();
    held_reads = HELD_AFTER_END;
    page_counter += job_pages;
    event("job received: %zu bytes, %u pages", job_len, job_pages);
    job_len = 0;
  }
}

/* One GDIR status packet. Called with the lock held. */
static void status_packet(unsigned char *p) {
  int receiving = job_len > 0, held = receiving || held_reads > 0;
  memset(p, 0, 64);
  memcpy(p, "GDIR", 4);
  put_le32(p + 0x10, receiving ? 0 : job_pages);
  put_le32(p + 0x1c, 0x02000000); /* free image memory */
  p[0x22] = held ? 1 : 0;
  p[0x2b] = 0x50; /* the bits the SP 211 always sets; tray 1 has paper */
  p[0x34] = TONER_PERCENT;
  event("status packet: held %d", held);
  if (!receiving && held_reads > 0) held_reads--;
}

int LIBUSB_CALL libusb_bulk_transfer(libusb_device_handle *h, unsigned char endpoint,
                                     unsigned char *data, int length, int *transferred,
                                     unsigned int timeout) {
  (void)timeout;
  check_handle(h, "libusb_bulk_transfer");
  if (!h->claimed) violation("bulk transfer without the interface");
  if (length <= 0) violation("zero-length bulk transfer on 0x%02x (it wedges the SP 211)", endpoint);
  if (endpoint == EP_OUT) {
    pthread_mutex_lock(&lock);
    receive(data, (size_t)length);
    pthread_mutex_unlock(&lock);
    *transferred = length;
    return 0;
  }
  if (endpoint == EP_IN) {
    if (length < 64) violation("status read of %d bytes", length);
    /* the real printer sends one packet every 3.5 s */
    struct timespec ts = {0, 100000000};
    nanosleep(&ts, NULL);
    pthread_mutex_lock(&lock);
    status_packet(data);
    pthread_mutex_unlock(&lock);
    *transferred = 64;
    return 0;
  }
  violation("bulk transfer on endpoint 0x%02x", endpoint);
}

const char *LIBUSB_CALL libusb_strerror(int code) {
  return code == LIBUSB_ERROR_BUSY ? "Resource busy" : "Simulated USB error";
}

/* ---- not simulated: PAPPL's own USB code, which must not run --------------- */

/* imported by PAPPL 1.4.13, not by 1.3.1 */
int LIBUSB_CALL libusb_clear_halt(libusb_device_handle *h, unsigned char endpoint) {
  (void)h;
  (void)endpoint;
  violation("libusb_clear_halt() is not simulated");
}

int LIBUSB_CALL libusb_kernel_driver_active(libusb_device_handle *h, int iface) {
  (void)h;
  (void)iface;
  violation("libusb_kernel_driver_active() is not simulated");
}

int LIBUSB_CALL libusb_detach_kernel_driver(libusb_device_handle *h, int iface) {
  (void)h;
  (void)iface;
  violation("libusb_detach_kernel_driver() is not simulated");
}

libusb_device *LIBUSB_CALL libusb_ref_device(libusb_device *dev) {
  (void)dev;
  violation("libusb_ref_device() is not simulated");
}

void LIBUSB_CALL libusb_unref_device(libusb_device *dev) {
  (void)dev;
  violation("libusb_unref_device() is not simulated");
}
