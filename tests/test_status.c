/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Unit tests of the parts that need no PAPPL. No printer needed: the packets
 * below were captured from a Ricoh SP 211 (firmware V1.06).
 *
 *   make test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lilo2.h"
#include "sp211_config.h"
#include "sp211_json.h"
#include "sp211_power.h"
#include "sp211_restart.h"
#include "sp211_send.h"
#include "sp211_state.h"
#include "sp211_status.h"
#include "sp211_track.h"
#include "sp211_usb.h"

static int failures, checks;
#define CHECK(cond)                                                     \
  do {                                                                  \
    checks++;                                                           \
    if (!(cond)) {                                                      \
      failures++;                                                       \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
    }                                                                   \
  } while (0)

static void from_hex(const char *hex, unsigned char *out, size_t n) {
  for (size_t i = 0; i < n; i++) {
    unsigned v;
    sscanf(hex + 2 * i, "%2x", &v);
    out[i] = (unsigned char)v;
  }
}

/* idle, paper present, toner 75 % */
static const char IDLE_HEX[] =
    "47444952000000000000000000000000000000000000000000000000043a1307"
    "00000000000000100000005009090000010100004b0000000060000000000000";
/* job held by the printer, tray empty (red LED) */
static const char PAPER_OUT_HEX[] =
    "474449520000000000000000000000000000000000000000000000008c961207"
    "00000100000000100000007009090000010100004b0000000060000000000000";

static unsigned char IDLE[64], PAPER_OUT[64];

static void test_decode(void) {
  sp211_status st;
  CHECK(sp211_decode_gdir(IDLE, 64, &st));
  CHECK(st.toner_percent == 75);
  CHECK(!st.paper_out);
  CHECK(st.jobs_pending == 0);
  CHECK(st.free_memory == 0x07133a04);
  CHECK(st.status_code == 0);

  CHECK(sp211_decode_gdir(PAPER_OUT, 64, &st));
  CHECK(st.paper_out);
  CHECK(st.jobs_pending == 1);
  CHECK(st.free_memory == 0x07133a04 - 41848);

  CHECK(!sp211_decode_gdir(IDLE, 63, &st));          /* too short */
  CHECK(!sp211_decode_gdir(NULL, 64, &st));
  unsigned char bad[64];
  memcpy(bad, IDLE, 64);
  bad[0] = 'X';
  CHECK(!sp211_decode_gdir(bad, 64, &st));           /* wrong marker */
  memcpy(bad, IDLE, 64);
  bad[0x34] = 200;
  CHECK(sp211_decode_gdir(bad, 64, &st) && st.toner_percent == -1);
}

typedef struct { int n; sp211_status last; } seen_t;
static void on_status(const sp211_status *st, void *arg) {
  seen_t *s = arg;
  s->n++;
  s->last = *st;
}

static void test_stream(void) {
  sp211_stream s = {0};
  seen_t seen = {0};
  unsigned char buf[4 + 64 + 64 + 30];
  memcpy(buf, "junk", 4);
  memcpy(buf + 4, IDLE, 64);
  memcpy(buf + 68, PAPER_OUT, 64);
  memcpy(buf + 132, IDLE, 30);                       /* partial third packet */
  CHECK(sp211_stream_feed(&s, buf, sizeof buf, on_status, &seen) == 2);
  CHECK(seen.n == 2 && seen.last.paper_out);
  CHECK(sp211_stream_feed(&s, IDLE + 30, 34, on_status, &seen) == 1);
  CHECK(seen.n == 3 && !seen.last.paper_out);

  /* one byte at a time, marker split across reads, stray 'G' before it */
  sp211_stream t = {0};
  seen_t one = {0};
  int found = sp211_stream_feed(&t, (const unsigned char *)"zzGG", 4, on_status, &one);
  for (int i = 1; i < 64; i++) found += sp211_stream_feed(&t, IDLE + i, 1, on_status, &one);
  CHECK(found == 1 && one.n == 1 && one.last.toner_percent == 75);

  /* NULL callback is allowed */
  sp211_stream u = {0};
  CHECK(sp211_stream_feed(&u, IDLE, 64, NULL, NULL) == 1);
}

/* Registers read from the printer: counter 184, toner 75 %, 6 misfeeds (the
 * maintenance page printed at the time showed the same values). The
 * identifier inside register 0x27 is replaced by a dummy. */
static const char REG1_HEX[] =
    "4744494c014b000000000000000000000000000000000000"
    "56312e30360000000000000056312e3036000000b8000000"
    "00010100010101000101000001008000";
static const char REG27_HEX[] =
    "4744494c27000000000000000000000000000000000000000600000006000000"
    "000000000000000100af41303030423030303030300002000000000000000000";

static void test_counters(void) {
  unsigned char reg1[64], reg27[64], reg3[64] = {'G', 'D', 'I', 'L', 3};
  from_hex(REG1_HEX, reg1, 64);
  from_hex(REG27_HEX, reg27, 64);
  reg3[0x3c] = 0xb8;

  sp211_counters c;
  sp211_counters_init(&c);
  CHECK(!c.have_pages && c.toner_percent == -1);
  CHECK(sp211_decode_register1(reg1, 64, &c));
  CHECK(c.have_pages && c.page_counter == 184 && c.toner_percent == 75);
  CHECK(!strcmp(c.firmware, "V1.06"));
  unsigned char odd[64];
  memcpy(odd, reg1, 64);
  odd[0x19] = 0x01;                                    /* not text: ignored */
  sp211_counters alt0;
  sp211_counters_init(&alt0);
  CHECK(sp211_decode_register1(odd, 64, &alt0) && alt0.firmware[0] == '\0');
  CHECK(sp211_decode_misfeeds(reg27, 64, &c));
  CHECK(c.have_misfeeds && c.misfeed_total == 6 && c.misfeed_tray1 == 6);

  sp211_counters alt;
  sp211_counters_init(&alt);
  CHECK(sp211_decode_register3(reg3, 64, &alt) && alt.page_counter == 184);
  CHECK(!sp211_decode_register1(reg3, 64, &alt));      /* wrong register */
  CHECK(!sp211_decode_register1(NULL, 64, &alt));
  CHECK(!sp211_decode_register1(reg1, 63, &alt));
  CHECK(!sp211_decode_misfeeds(reg1, 64, &alt));
}

static void test_uri_serial(void) {
  char serial[32];
  CHECK(sp211_usb_uri_serial("usb://RICOH/SP%20211?serial=XY1Z234A", serial, sizeof serial));
  CHECK(!strcmp(serial, "XY1Z234A"));
  CHECK(sp211_usb_uri_serial("usb://RICOH/SP%20211?serial=AB%20C&interface=1", serial, sizeof serial));
  CHECK(!strcmp(serial, "AB C"));
  CHECK(!sp211_usb_uri_serial("usb://RICOH/SP%20211", serial, sizeof serial));
  CHECK(!sp211_usb_uri_serial(NULL, serial, sizeof serial));
  CHECK(sp211_usb_uri_serial("usb://x?serial=1234567890", serial, 5) && !strcmp(serial, "1234"));
  /* built without libusb here: the reader reports "not reachable" */
  sp211_counters c;
  c.have_pages = 1;
  CHECK(sp211_usb_read_counters(NULL, 1, &c) == 0 || c.have_pages);
}

static void test_internal_page(void) {
  unsigned char buf[64];
  size_t n = sp211_usb_internal_page_request(SP211_PAGE_TEST, buf, sizeof buf);
  /* the request Ricoh's tool sends, captured (docs/STATUS_PROTOCOL.md) */
  static const char want[] = "\x62\xff\x00@SDC_SET08TESTPAGE11GDITESTPAGE";
  CHECK(n == sizeof want - 1 && !memcmp(buf, want, n));
  n = sp211_usb_internal_page_request(SP211_PAGE_MAINTENANCE, buf, sizeof buf);
  CHECK(n == 3 + strlen("@SDC_SET08TESTPAGE14GDIMAINTENANCE") &&
        !memcmp(buf + 3, "@SDC_SET08TESTPAGE14GDIMAINTENANCE", n - 3));
  CHECK(sp211_usb_internal_page_request("SELFTEST", buf, sizeof buf) == 0); /* only these two */
  CHECK(sp211_usb_internal_page_request(NULL, buf, sizeof buf) == 0);
  CHECK(sp211_usb_internal_page_request(SP211_PAGE_TEST, buf, 10) == 0);    /* too small */
}

static void test_json(void) {
  sp211_buf b = {0};
  CHECK(!strcmp(sp211_buf_text(&b), ""));
  sp211_buf_cat(&b, "{\"name\":");
  sp211_buf_json_string(&b, "a\"b\\c\n\x01\xc3\xa9");
  sp211_buf_printf(&b, ",\"n\":%d,\"x\":", 42);
  sp211_buf_json_string(&b, NULL);
  sp211_buf_cat(&b, "}");
  CHECK(!b.failed);
  CHECK(!strcmp(sp211_buf_text(&b),
               "{\"name\":\"a\\\"b\\\\c\\n\\u0001\xc3\xa9\",\"n\":42,\"x\":null}"));
  for (int i = 0; i < 1000; i++) sp211_buf_cat(&b, "0123456789"); /* grows */
  CHECK(!b.failed && b.len == strlen(sp211_buf_text(&b)) && b.len > 10000);
  sp211_buf_free(&b);
  CHECK(b.s == NULL && b.len == 0);
}

/* The JSON string written for text. */
static int json_is(const char *text, const char *want) {
  sp211_buf b = {0};
  sp211_buf_json_string(&b, text);
  int ok = !b.failed && !strcmp(sp211_buf_text(&b), want) && b.len == strlen(want);
  if (!ok) fprintf(stderr, "got %s, want %s\n", sp211_buf_text(&b), want);
  sp211_buf_free(&b);
  return ok;
}

static void test_json_strings(void) {
  CHECK(json_is("", "\"\""));
  CHECK(json_is("invoice.pdf", "\"invoice.pdf\""));
  CHECK(json_is("\"", "\"\\\"\""));
  CHECK(json_is("\\", "\"\\\\\""));
  CHECK(json_is("C:\\a \"b\".pdf", "\"C:\\\\a \\\"b\\\".pdf\""));
  CHECK(json_is("\\n", "\"\\\\n\""));               /* two characters, not a newline */
  CHECK(json_is("a/b 'c'", "\"a/b 'c'\""));          /* nothing to escape */
  CHECK(json_is("\n\r\t", "\"\\n\\r\\t\""));
  CHECK(json_is("\b\f\x1b\x1f", "\"\\u0008\\u000c\\u001b\\u001f\""));
  CHECK(json_is(" \x7f", "\" \x7f\""));              /* not control characters in JSON */

  /* every control character is escaped */
  for (int c = 1; c < 0x20; c++) {
    char in[2] = {(char)c, '\0'};
    sp211_buf b = {0};
    sp211_buf_json_string(&b, in);
    const unsigned char *p = (const unsigned char *)sp211_buf_text(&b);
    while (*p >= 0x20) p++;
    CHECK(!*p && b.len >= 4 && sp211_buf_text(&b)[1] == '\\');
    sp211_buf_free(&b);
  }

  /* UTF-8 of 2, 3 and 4 bytes is kept, and so are invalid bytes */
  CHECK(json_is("\xc3\xa9t\xc3\xa9 \xe2\x82\xac \xf0\x9f\x96\xa8",
                "\"\xc3\xa9t\xc3\xa9 \xe2\x82\xac \xf0\x9f\x96\xa8\""));
  CHECK(json_is("\xff\xc3", "\"\xff\xc3\""));
}

static void test_json_objects(void) {
  sp211_buf b = {0};
  sp211_buf_cat(&b, NULL);                           /* nothing appended */
  CHECK(!b.failed && b.len == 0 && !strcmp(sp211_buf_text(&b), ""));

  /* nested object and list, appended piece by piece */
  sp211_buf_printf(&b, "{\"id\":%d,\"name\":", 12);
  sp211_buf_json_string(&b, "a \"b\"");
  sp211_buf_cat(&b, ",\"list\":[");
  sp211_buf_cat(&b, "]}");
  CHECK(!strcmp(sp211_buf_text(&b), "{\"id\":12,\"name\":\"a \\\"b\\\"\",\"list\":[]}"));
  sp211_buf_free(&b);

  /* a freed buffer can be used again; one printf larger than the first
   * allocation, after some text */
  char long_text[1001];
  memset(long_text, 'x', 1000);
  long_text[1000] = '\0';
  sp211_buf_cat(&b, "[");
  sp211_buf_printf(&b, "\"%s\"", long_text);
  sp211_buf_cat(&b, "]");
  CHECK(!b.failed && b.len == 1004 && strlen(sp211_buf_text(&b)) == 1004);
  CHECK(!strncmp(sp211_buf_text(&b), "[\"xx", 4) && !strcmp(sp211_buf_text(&b) + 1000, "xx\"]"));
  sp211_buf_free(&b);

  /* after a failure nothing more is appended */
  sp211_buf_cat(&b, "{");
  b.failed = true;
  sp211_buf_cat(&b, "a");
  sp211_buf_printf(&b, "%d", 1);
  sp211_buf_json_string(&b, "b");
  CHECK(b.failed && !strcmp(sp211_buf_text(&b), "{"));
  sp211_buf_free(&b);
  CHECK(!b.failed);
}

/* The fields of the state message built without PAPPL (docs/MQTT.md, State). */
static void test_state(void) {
  CHECK(!strcmp(sp211_state_toner(-1), "unknown"));
  CHECK(!strcmp(sp211_state_toner(0), "empty"));
  CHECK(!strcmp(sp211_state_toner(1), "low"));
  CHECK(!strcmp(sp211_state_toner(10), "low"));
  CHECK(!strcmp(sp211_state_toner(11), "ok"));
  CHECK(!strcmp(sp211_state_toner(100), "ok"));

  /* nothing read yet: numbers are null */
  sp211_app_status st = {.toner_percent = -1};
  sp211_buf b = {0};
  sp211_state_supplies(&b, &st);
  CHECK(!strcmp(sp211_buf_text(&b),
                ",\"toner\":null,\"toner_state\":\"unknown\",\"pages_total\":null,\"misfeeds\":null"));
  sp211_buf_free(&b);

  /* the values of the example in docs/MQTT.md */
  st.toner_percent = 9;
  st.have_pages = true;
  st.pages = 205;
  st.have_misfeeds = true;
  st.misfeeds = 6;
  sp211_state_supplies(&b, &st);
  CHECK(!strcmp(sp211_buf_text(&b),
                ",\"toner\":9,\"toner_state\":\"low\",\"pages_total\":205,\"misfeeds\":6"));
  sp211_buf_free(&b);

  /* zero is a value, not null; the counters are unsigned */
  st.toner_percent = 0;
  st.pages = 4294967295u;
  st.misfeeds = 0;
  sp211_state_supplies(&b, &st);
  CHECK(!strcmp(sp211_buf_text(&b),
                ",\"toner\":0,\"toner_state\":\"empty\",\"pages_total\":4294967295,\"misfeeds\":0"));
  sp211_buf_free(&b);

  char t[40];
  sp211_state_time(0, t, sizeof t);
  CHECK(!strcmp(t, "1970-01-01T00:00:00+00:00"));
  const time_t off = 1795637778; /* 2026-11-25T20:16:18 UTC */
  sp211_state_time(off, t, sizeof t);
  CHECK(!strcmp(t, "2026-11-25T20:16:18+00:00"));

  /* no plug linked: off_at is null */
  sp211_power p;
  sp211_power_init(&p);
  sp211_state_power(&b, &p, false);
  CHECK(!strcmp(sp211_buf_text(&b),
                ",\"power\":\"OFF\",\"linked\":false,\"auto_on\":\"ON\",\"auto_off\":\"ON\","
                "\"delay\":15,\"off_at\":null"));
  sp211_buf_free(&b);

  /* linked, on and idle: the example in docs/MQTT.md */
  sp211_power_set(&p, true, off - 15 * 60);
  sp211_power_step(&p, true, false, off - 15 * 60);
  sp211_state_power(&b, &p, false);
  CHECK(!strcmp(sp211_buf_text(&b),
                ",\"power\":\"ON\",\"linked\":true,\"auto_on\":\"ON\",\"auto_off\":\"ON\","
                "\"delay\":15,\"off_at\":\"2026-11-25T20:16:18+00:00\""));
  sp211_buf_free(&b);

  /* busy: no auto off; settings changed */
  p.auto_on = false;
  p.delay_min = 240;
  sp211_state_power(&b, &p, true);
  CHECK(!strcmp(sp211_buf_text(&b),
                ",\"power\":\"ON\",\"linked\":true,\"auto_on\":\"OFF\",\"auto_off\":\"ON\","
                "\"delay\":240,\"off_at\":null"));
  sp211_buf_free(&b);
  p.auto_off = false;
  sp211_state_power(&b, &p, false);
  CHECK(strstr(sp211_buf_text(&b), "\"auto_off\":\"OFF\"") &&
        strstr(sp211_buf_text(&b), "\"off_at\":null"));
  sp211_buf_free(&b);
}

static void test_power(void) {
  sp211_power p;
  time_t t = 1000000;
  sp211_power_init(&p);
  CHECK(p.auto_on && p.auto_off && p.delay_min == 15 && !p.linked && !p.on);
  CHECK(sp211_power_clamp_delay(0) == 1 && sp211_power_clamp_delay(500) == 240 &&
        sp211_power_clamp_delay(30) == 30);

  /* not linked: the switch only mirrors the printer, nothing is decided */
  CHECK(sp211_power_step(&p, true, false, t) && p.on);
  CHECK(sp211_power_step(&p, false, true, t + 1) && !p.on);    /* no auto on */
  CHECK(!sp211_power_step(&p, false, true, t + 2) && !p.on);
  CHECK(sp211_power_off_at(&p, false) == 0);

  /* Home Assistant links the plug: it is off */
  sp211_power_set(&p, false, t);
  CHECK(p.linked && !p.on);
  /* idle and off: stays off */
  CHECK(!sp211_power_step(&p, false, false, t + 10) && !p.on);
  /* a job arrives: auto on */
  CHECK(sp211_power_step(&p, false, true, t + 20) && p.on);
  CHECK(sp211_power_off_at(&p, true) == 0);                    /* never while busy */
  /* the printer boots and prints; still busy */
  CHECK(!sp211_power_step(&p, true, true, t + 60) && p.on);
  /* the job ends: idle period starts, off 15 min later */
  CHECK(!sp211_power_step(&p, true, false, t + 100) && p.on);
  CHECK(sp211_power_off_at(&p, false) == t + 100 + 15 * 60);
  CHECK(!sp211_power_step(&p, true, false, t + 100 + 15 * 60 - 1) && p.on);
  CHECK(sp211_power_step(&p, true, false, t + 100 + 15 * 60) && !p.on);
  CHECK(sp211_power_off_at(&p, false) == 0);
  /* the printer has not lost power yet: off stays off (the plug decides) */
  CHECK(!sp211_power_step(&p, true, false, t + 100 + 15 * 60 + 5) && !p.on);

  /* switched on by hand: a new idle period, not an immediate auto off */
  sp211_power_set(&p, true, t + 5000);
  CHECK(!sp211_power_step(&p, true, false, t + 5001) && p.on);
  CHECK(sp211_power_off_at(&p, false) == t + 5000 + 15 * 60);

  /* a job during the idle period restarts it */
  CHECK(!sp211_power_step(&p, true, true, t + 5100) && p.on);
  CHECK(!sp211_power_step(&p, true, false, t + 5200) && p.on);
  CHECK(sp211_power_off_at(&p, false) == t + 5200 + 15 * 60);

  /* auto off disabled: stays on */
  p.auto_off = false;
  CHECK(!sp211_power_step(&p, true, false, t + 99999) && p.on);
  CHECK(sp211_power_off_at(&p, false) == 0);

  /* auto on disabled: a job waits for someone to switch the printer on */
  sp211_power_set(&p, false, t + 100000);
  p.auto_on = false;
  CHECK(!sp211_power_step(&p, false, true, t + 100001) && !p.on);
}

static void test_broker(void) {
  sp211_broker b;
  const char *err;

  CHECK(sp211_parse_broker(NULL, NULL, NULL, &b, &err) == 0 && !err);
  CHECK(sp211_parse_broker("  ", NULL, NULL, &b, &err) == 0 && !err);

  CHECK(sp211_parse_broker("192.168.1.52", NULL, NULL, &b, &err) == 1);
  CHECK(!strcmp(b.host, "192.168.1.52") && b.port == 1883 && !b.tls);
  CHECK(sp211_parse_broker(" broker.lan:1884 ", NULL, NULL, &b, &err) == 1);
  CHECK(!strcmp(b.host, "broker.lan") && b.port == 1884 && !b.tls);
  CHECK(sp211_parse_broker("192.168.1.52", " 1885 ", NULL, &b, &err) == 1 && b.port == 1885);
  CHECK(sp211_parse_broker("192.168.1.52:1884", "1885", NULL, &b, &err) == 1 && b.port == 1885);
  CHECK(sp211_parse_broker("192.168.1.52", "", NULL, &b, &err) == 1 && b.port == 1883);

  /* schemes */
  CHECK(sp211_parse_broker("mqtts://ha.lan", NULL, NULL, &b, &err) == 1);
  CHECK(!strcmp(b.host, "ha.lan") && b.port == 8883 && b.tls);
  CHECK(sp211_parse_broker("MQTTS://ha.lan:9883/", NULL, NULL, &b, &err) == 1);
  CHECK(!strcmp(b.host, "ha.lan") && b.port == 9883 && b.tls);
  CHECK(sp211_parse_broker("mqtt://ha.lan", NULL, NULL, &b, &err) == 1 && b.port == 1883 && !b.tls);
  CHECK(sp211_parse_broker("ha.lan", NULL, "yes", &b, &err) == 1 && b.port == 8883 && b.tls);
  CHECK(sp211_parse_broker("mqtts://ha.lan", NULL, "no", &b, &err) == 1 && b.port == 1883 && !b.tls);
  CHECK(sp211_parse_broker("ha.lan", "8884", "true", &b, &err) == 1 && b.port == 8884 && b.tls);

  /* IPv6 */
  CHECK(sp211_parse_broker("[fd00::5]:1884", NULL, NULL, &b, &err) == 1);
  CHECK(!strcmp(b.host, "fd00::5") && b.port == 1884);
  CHECK(sp211_parse_broker("mqtts://[fd00::5]", NULL, NULL, &b, &err) == 1);
  CHECK(!strcmp(b.host, "fd00::5") && b.port == 8883 && b.tls);
  CHECK(sp211_parse_broker("fd00::5", NULL, NULL, &b, &err) == 1);
  CHECK(!strcmp(b.host, "fd00::5") && b.port == 1883);

  /* errors name the variable */
  CHECK(sp211_parse_broker("ha.lan:port", NULL, NULL, &b, &err) == -1 && !strcmp(err, "MQTT_HOST"));
  CHECK(sp211_parse_broker("ha.lan:0", NULL, NULL, &b, &err) == -1 && !strcmp(err, "MQTT_HOST"));
  CHECK(sp211_parse_broker("ha.lan:", NULL, NULL, &b, &err) == -1 && !strcmp(err, "MQTT_HOST"));
  CHECK(sp211_parse_broker(":1883", NULL, NULL, &b, &err) == -1 && !strcmp(err, "MQTT_HOST"));
  CHECK(sp211_parse_broker("http://ha.lan", NULL, NULL, &b, &err) == -1 && !strcmp(err, "MQTT_HOST"));
  CHECK(sp211_parse_broker("mqtt://", NULL, NULL, &b, &err) == -1 && !strcmp(err, "MQTT_HOST"));
  CHECK(sp211_parse_broker("[fd00::5", NULL, NULL, &b, &err) == -1 && !strcmp(err, "MQTT_HOST"));
  CHECK(sp211_parse_broker("ha.lan", "65536", NULL, &b, &err) == -1 && !strcmp(err, "MQTT_PORT"));
  CHECK(sp211_parse_broker("ha.lan", "18 83", NULL, &b, &err) == -1 && !strcmp(err, "MQTT_PORT"));
  CHECK(sp211_parse_broker("ha.lan", NULL, "maybe", &b, &err) == -1 && !strcmp(err, "MQTT_TLS"));

  CHECK(sp211_parse_bool("Yes", 0) == 1 && sp211_parse_bool("OFF", 1) == 0);
  CHECK(sp211_parse_bool(NULL, 1) == 1 && sp211_parse_bool(" ", 0) == 0);
  CHECK(sp211_parse_bool("2", 0) == -1);
}

/* Values as systemd hands them over from /etc/default/sp211-printer-app: it
 * removes the quotes and the spaces around a value, and takes a comment at the
 * end of a line as part of it (docs/MQTT.md, The settings file). */
static int broker_error(const char *host, const char *port, const char *tls, const char *want) {
  sp211_broker b;
  const char *err = NULL;
  return sp211_parse_broker(host, port, tls, &b, &err) == -1 && err && !strcmp(err, want);
}

static void test_config_values(void) {
  sp211_broker b;
  const char *err = "stale";

  /* every spelling of yes and no, in any case, spaces around */
  static const char *const yes[] = {"yes", "YES", "true", "True", "on", "On", "1", " yes\t", "on\r\n"};
  static const char *const no[] = {"no", "No", "false", "FALSE", "off", "OFF", "0", "  0 "};
  for (size_t i = 0; i < sizeof yes / sizeof yes[0]; i++) CHECK(sp211_parse_bool(yes[i], 0) == 1);
  for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) CHECK(sp211_parse_bool(no[i], 1) == 0);
  CHECK(sp211_parse_bool("", 1) == 1 && sp211_parse_bool("", 0) == 0);

  /* invalid: other words, quotes left in the value, comment on the line */
  static const char *const bad[] = {"y",     "n",    "yess",          "10", "-1", "oui",
                                    "\"yes\"", "'no'", "yes # comment", "yes yes yes yes yes"};
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(sp211_parse_bool(bad[i], 1) == -1);

  /* success clears the error; with MQTT off the other settings are not read */
  CHECK(sp211_parse_broker("ha.lan", NULL, NULL, &b, &err) == 1 && !err);
  CHECK(sp211_parse_broker("", "port", "maybe", &b, &err) == 0 && !err);
  CHECK(sp211_parse_broker("ha.lan", "  ", "  ", &b, &err) == 1 && b.port == 1883 && !b.tls);

  /* the limits of a port */
  CHECK(sp211_parse_broker("ha.lan", "1", NULL, &b, &err) == 1 && b.port == 1);
  CHECK(sp211_parse_broker("ha.lan", "65535", NULL, &b, &err) == 1 && b.port == 65535);
  CHECK(sp211_parse_broker("ha.lan:65535", NULL, NULL, &b, &err) == 1 && b.port == 65535);
  CHECK(broker_error("ha.lan:65536", NULL, NULL, "MQTT_HOST"));
  CHECK(broker_error("ha.lan", "0", NULL, "MQTT_PORT"));
  CHECK(broker_error("ha.lan", "-1", NULL, "MQTT_PORT"));
  CHECK(broker_error("ha.lan", "+1883", NULL, "MQTT_PORT"));
  CHECK(broker_error("ha.lan", "1883x", NULL, "MQTT_PORT"));
  CHECK(broker_error("ha.lan", "99999999999999999999", NULL, "MQTT_PORT"));
  CHECK(broker_error("ha.lan", "1883 # broker", NULL, "MQTT_PORT"));
  CHECK(broker_error("ha.lan", "'1883'", NULL, "MQTT_PORT"));
  CHECK(broker_error("ha.lan", "\"1883\"", NULL, "MQTT_PORT"));
  CHECK(broker_error("ha.lan", NULL, "'yes'", "MQTT_TLS"));
  CHECK(broker_error("ha.lan:1884 # broker", NULL, NULL, "MQTT_HOST"));

  /* brackets */
  CHECK(broker_error("[]", NULL, NULL, "MQTT_HOST"));
  CHECK(broker_error("[fd00::5]1884", NULL, NULL, "MQTT_HOST"));
  CHECK(broker_error("[fd00::5]:", NULL, NULL, "MQTT_HOST"));

  /* a name too long for the field is cut, without overflowing it */
  char host[400];
  memset(host, 'a', sizeof host - 1);
  host[sizeof host - 1] = '\0';
  CHECK(sp211_parse_broker(host, NULL, NULL, &b, &err) == 1 && strlen(b.host) == sizeof b.host - 1);
}

/* The settings file the package installs: everything commented out, every
 * setting there once, and the example values accepted once their "#" is
 * removed. Run from the top of the repository, as "make test" does. */
static void test_default_file(void) {
  static const char *const names[] = {
      "MQTT_HOST",         "MQTT_PORT",      "MQTT_USERNAME",         "MQTT_PASSWORD",
      "MQTT_TLS",          "MQTT_CA_FILE",   "MQTT_CERT_FILE",        "MQTT_KEY_FILE",
      "MQTT_TLS_INSECURE", "MQTT_DISCOVERY", "MQTT_DISCOVERY_PREFIX", "MQTT_TOPIC",
      "PRINTER_WEB_URL"};
  enum { N = sizeof names / sizeof names[0] };
  char value[N][128] = {{0}};
  int seen[N] = {0};

  FILE *f = fopen("packaging/sp211-printer-app.default", "r");
  CHECK(f != NULL);
  if (!f) return;
  char line[256];
  while (fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = '\0';
    CHECK(!line[0] || line[0] == '#'); /* no setting is active */
    if (line[0] != '#') continue;
    size_t n = strspn(line + 1, "ABCDEFGHIJKLMNOPQRSTUVWXYZ_");
    if (!n || line[1 + n] != '=') continue; /* prose */
    size_t i = 0;
    while (i < N && (strlen(names[i]) != n || strncmp(line + 1, names[i], n))) i++;
    CHECK(i < N); /* a known setting */
    if (i == N) continue;
    seen[i]++;
    snprintf(value[i], sizeof value[i], "%s", line + 2 + n);
    /* the format the file states: no space around "=", no comment after */
    CHECK(value[i][0] && !strchr(value[i], ' ') && !strchr(value[i], '#'));
  }
  fclose(f);
  for (int i = 0; i < N; i++) CHECK(seen[i] == 1);

  /* the example values; indexes as in names[] */
  sp211_broker b;
  const char *err;
  CHECK(sp211_parse_broker(value[0], value[1], NULL, &b, &err) == 1);
  CHECK(!strcmp(b.host, value[0]) && b.port == SP211_MQTT_PORT && !b.tls);
  CHECK(sp211_parse_broker(value[0], NULL, value[4], &b, &err) == 1);
  CHECK(b.tls && b.port == SP211_MQTTS_PORT);
  /* the examples of MQTT_TLS_INSECURE and MQTT_DISCOVERY are their defaults */
  CHECK(sp211_parse_bool(value[8], -1) == 0);
  CHECK(sp211_parse_bool(value[9], -1) == 1);
}

static int settings_path_is(const char *state_file, const char *spool_dir, const char *want) {
  char path[1024];
  sp211_mqtt_settings_path(state_file, spool_dir, path, sizeof path);
  return !strcmp(path, want);
}

static void test_mqtt_settings_path(void) {
  /* the Debian service: a spool directory and no state-file option */
  CHECK(settings_path_is(NULL, "/var/lib/sp211-printer-app",
                         "/var/lib/sp211-printer-app/sp211-mqtt.conf"));
  CHECK(settings_path_is(NULL, NULL, "/var/lib/sp211-mqtt.conf"));

  /* state-file given: next to it, whatever the spool directory */
  CHECK(settings_path_is("/etc/sp211/sp211-printer-app.state", "/var/spool/sp211",
                         "/etc/sp211/sp211-mqtt.conf"));
  CHECK(settings_path_is("/etc/sp211/state", NULL, "/etc/sp211/sp211-mqtt.conf"));
  CHECK(settings_path_is("/srv/data.d/state", "/tmp/spool", "/srv/data.d/sp211-mqtt.conf"));
  CHECK(settings_path_is("/state", "/tmp/spool", "/sp211-mqtt.conf"));
  /* relative to the same working directory as the state file */
  CHECK(settings_path_is("data/state", "/tmp/spool", "data/sp211-mqtt.conf"));
  CHECK(settings_path_is("state", "/tmp/spool", "sp211-mqtt.conf"));

  /* an empty state-file option counts as not given */
  CHECK(settings_path_is("", "/tmp/spool", "/tmp/spool/sp211-mqtt.conf"));
}

static void test_toner_save(void) {
  /* draft saves toner, whatever the job and the printer say */
  CHECK(sp211_toner_save(SP211_QUALITY_DRAFT, NULL, 0) == 1);
  CHECK(sp211_toner_save(SP211_QUALITY_DRAFT, "false", 0) == 1);
  CHECK(sp211_toner_save(SP211_QUALITY_DRAFT, NULL, 1) == 1);
  /* high does not */
  CHECK(sp211_toner_save(SP211_QUALITY_HIGH, NULL, 1) == 0);
  CHECK(sp211_toner_save(SP211_QUALITY_HIGH, "true", 1) == 0);
  /* normal follows the printer's setting */
  CHECK(sp211_toner_save(SP211_QUALITY_NORMAL, NULL, 0) == 0);
  CHECK(sp211_toner_save(SP211_QUALITY_NORMAL, NULL, 1) == 1);
  /* unless the job has its own "toner-save" */
  CHECK(sp211_toner_save(SP211_QUALITY_NORMAL, "true", 0) == 1);
  CHECK(sp211_toner_save(SP211_QUALITY_NORMAL, "false", 1) == 0);
  /* a value that is not a boolean is ignored */
  CHECK(sp211_toner_save(SP211_QUALITY_NORMAL, "", 1) == 1);
  CHECK(sp211_toner_save(SP211_QUALITY_NORMAL, "maybe", 0) == 0);
  CHECK(sp211_toner_save(SP211_QUALITY_NORMAL, "maybe", 1) == 1);
  /* no quality at all: as normal */
  CHECK(sp211_toner_save(0, NULL, 0) == 0);
  CHECK(sp211_toner_save(0, NULL, 1) == 1);

  sp211_buf b = {0};
  sp211_state_toner_save(&b, false);
  CHECK(!strcmp(sp211_buf_text(&b), ",\"toner_save\":\"OFF\""));
  sp211_buf_free(&b);
  sp211_state_toner_save(&b, true);
  CHECK(!strcmp(sp211_buf_text(&b), ",\"toner_save\":\"ON\""));
  sp211_buf_free(&b);
}

static int layout_is(unsigned xres, unsigned yres, int hires, unsigned margin_x,
                     unsigned margin_y, unsigned repeat, unsigned merge) {
  sp211_raster_layout l;
  memset(&l, 0xff, sizeof l);
  return sp211_raster_layout_for(xres, yres, &l) && l.hires == hires && l.margin_x == margin_x &&
         l.margin_y == margin_y && l.repeat == repeat && l.merge == merge;
}

static void test_raster_layout(void) {
  /* the printer's own resolutions */
  CHECK(layout_is(600, 600, 0, 100, 100, 1, 1));
  CHECK(layout_is(1200, 600, 1, 200, 100, 1, 1));
  /* 600x300, the PWG raster form of a CUPS client's draft (RS600-1200 in
   * urf-supported): lines printed twice */
  CHECK(layout_is(600, 300, 0, 100, 50, 2, 1));
  /* 1200 dpi square: two lines make one */
  CHECK(layout_is(1200, 1200, 1, 200, 200, 1, 2));
  CHECK(layout_is(600, 1200, 0, 100, 200, 1, 2));
  CHECK(layout_is(1200, 300, 1, 200, 50, 2, 1));
  /* anything else is refused */
  sp211_raster_layout l;
  CHECK(!sp211_raster_layout_for(300, 300, &l));
  CHECK(!sp211_raster_layout_for(2400, 600, &l));
  CHECK(!sp211_raster_layout_for(600, 400, &l));
  CHECK(!sp211_raster_layout_for(0, 0, &l));
  /* exactly 600 or 1200 across with 300, 600 or 1200 lines: six in all */
  static const unsigned values[] = {0, 150, 300, 400, 600, 1200, 2400};
  int accepted = 0;
  for (size_t x = 0; x < sizeof values / sizeof *values; x++)
    for (size_t y = 0; y < sizeof values / sizeof *values; y++)
      accepted += sp211_raster_layout_for(values[x], values[y], &l);
  CHECK(accepted == 6);
}

/* The page numbers sent for jobs of three pages, as PAPPL calls the driver:
 * its raster path numbers them from 1 (1.3.1) or from 0 (1.4.13). The
 * printer gets 1, 2, 3 both times. */
static void test_page_numbers(void) {
  for (unsigned origin = 0; origin <= 1; origin++) {
    int pages = 0; /* a new job */
    for (unsigned pappl_page = origin; pappl_page < origin + 3; pappl_page++) {
      int sent = sp211_next_page_number(&pages);
      CHECK(sent == (int)(pappl_page - origin) + 1);
    }
    CHECK(pages == 3);
  }
}

/* The stream of a job of one page asking for copies, with the page sent
 * page_sends times, as the driver writes it. Gives the copies field of its job
 * header and the number of its pages. */
static void copies_of_stream(const char *format, int copies, int page_sends, int *header,
                             int *pages) {
  lilo2_buf out = {0};
  lilo2_job job = {0};
  job.copies = sp211_header_copies(format, copies);
  lilo2_job_header(&out, &job);

  unsigned char ink[128] = {0};
  int count = 0;
  for (int n = 0; n < page_sends; n++) {
    lilo2_page pg;
    memset(&pg, 0, sizeof pg);
    pg.width = sizeof ink;
    pg.height = 8;
    pg.pageno = sp211_next_page_number(&count);
    CHECK(lilo2_page_begin(&pg, &out) == 0);
    for (unsigned y = 0; y < pg.height; y++) lilo2_page_line(&pg, ink);
    lilo2_page_end(&pg);
  }
  lilo2_job_end(&out);

  /* GDIJ is first, its copies field a 16-bit big-endian number at byte 10 */
  CHECK(out.len > 12 && !memcmp(out.d, "GDIJ", 4));
  *header = out.d[10] << 8 | out.d[11];
  *pages = 0;
  for (size_t i = 0; i + 4 <= out.len; i++)
    if (!memcmp(out.d + i, "GDIP", 4)) (*pages)++;
  lilo2_buf_free(&out);
}

/* Three copies, as PAPPL calls the driver: its raster path sends the page once,
 * its image path (JPEG, PNG) once for each copy. Either way the printer must
 * be asked for three sheets, not nine. */
static void test_copies(void) {
  static const char *const rasters[] = {"image/pwg-raster", "image/urf"};
  static const char *const images[] = {"image/jpeg", "image/png"};
  int header, pages;

  for (int i = 0; i < 2; i++) {
    copies_of_stream(rasters[i], 3, 1, &header, &pages);
    CHECK(header == 3);
    CHECK(pages == 1);

    copies_of_stream(images[i], 3, 3, &header, &pages);
    CHECK(header == 1);
    CHECK(pages == 3);
  }

  CHECK(sp211_header_copies("image/pwg-raster", 1) == 1);
  CHECK(sp211_header_copies("image/pwg-raster", 0) == 1);
  CHECK(sp211_header_copies("image/jpeg", 1) == 1);
  /* not a format of PAPPL's raster path */
  CHECK(sp211_header_copies("application/octet-stream", 3) == 1);
  CHECK(sp211_header_copies(NULL, 3) == 1);
}

/* The list announced to clients. PAPPL takes entry 0 for draft, entry
 * count / 2 for normal and the last one for high. */
static void test_announced_resolutions(void) {
  CHECK(SP211_NUM_RESOLUTIONS == 3);
  CHECK(sp211_resolutions[0] == 600);                         /* draft */
  CHECK(sp211_resolutions[SP211_NUM_RESOLUTIONS / 2] == 600); /* normal */
  CHECK(sp211_resolutions[SP211_NUM_RESOLUTIONS - 1] == 1200); /* high */
  /* what each one prints: 600x600, and 1200x1200 as 1200x600 */
  CHECK(layout_is(600, 600, 0, 100, 100, 1, 1));
  CHECK(layout_is(1200, 1200, 1, 200, 200, 1, 2));
  for (int i = 0; i < SP211_NUM_RESOLUTIONS; i++) {
    sp211_raster_layout l;
    unsigned dpi = (unsigned)sp211_resolutions[i];
    CHECK(sp211_raster_layout_for(dpi, dpi, &l));
  }
}

/* ---- following a job on the printer (sp211_track.h) --------------------- */

/* A packet built from the idle one captured above, with the fields of
 * docs/STATUS_PROTOCOL.md: byte 0x22 the job held, bit 0x20 of byte 0x2B no
 * paper, bytes 0x10-0x13 the pages finished in the job. */
static void packet(sp211_status *st, int held, int paper_out, uint32_t pages) {
  unsigned char p[64];
  memcpy(p, IDLE, 64);
  p[0x22] = (unsigned char)held;
  if (paper_out) p[0x2b] |= 0x20;
  p[0x10] = (unsigned char)pages;
  p[0x11] = (unsigned char)(pages >> 8);
  p[0x12] = (unsigned char)(pages >> 16);
  p[0x13] = (unsigned char)(pages >> 24);
  memset(st, 0, sizeof *st);
  CHECK(sp211_decode_gdir(p, 64, st));
}

static int message_is(const sp211_track *t, const char *want) {
  char buf[160];
  return !strcmp(sp211_track_message(t, buf, sizeof buf), want);
}

static void test_track_decode(void) {
  sp211_status st;
  packet(&st, 1, 1, 0x01020304);
  CHECK(st.jobs_pending == 1 && st.paper_out && st.job_pages_done == 0x01020304);
  packet(&st, 0, 0, 0);
  CHECK(st.jobs_pending == 0 && !st.paper_out && st.job_pages_done == 0);
  /* the packet captured with the red LED: job held, tray empty */
  CHECK(sp211_decode_gdir(PAPER_OUT, 64, &st) && st.jobs_pending && st.paper_out);
}

static void test_track_normal(void) {
  sp211_track t;
  sp211_status idle, held0, held1, held2;
  packet(&idle, 0, 0, 0);
  packet(&held0, 1, 0, 0);
  packet(&held1, 1, 0, 1);
  packet(&held2, 1, 0, 2);
  time_t now = 1000;

  sp211_track_start(&t, now);
  CHECK(t.phase == SP211_TRACK_SENDING && !sp211_track_finished(&t));
  CHECK(sp211_track_read_due(&t, now));                    /* first read at once */
  sp211_track_read_ok(&t, now);
  CHECK(!sp211_track_read_due(&t, now + SP211_TRACK_SEND_READ_EVERY - 1));
  CHECK(sp211_track_read_due(&t, now + SP211_TRACK_SEND_READ_EVERY));
  /* not held yet while the data comes: not the end of anything */
  int c = sp211_track_packet(&t, &idle, now + 1);
  CHECK((c & SP211_TRACK_CHANGED_HELD) && (c & SP211_TRACK_CHANGED_PAPER));
  CHECK(t.phase == SP211_TRACK_SENDING && sp211_track_reasons(&t) == 0);
  CHECK(!(sp211_track_packet(&t, &held0, now + 2) & SP211_TRACK_CHANGED_PHASE));
  CHECK(t.held && t.seen_held && t.phase == SP211_TRACK_SENDING);

  CHECK(sp211_track_sent(&t, now + 3) & SP211_TRACK_CHANGED_PHASE);
  CHECK(t.phase == SP211_TRACK_PRINTING && !sp211_track_read_due(&t, now + 100));
  CHECK(message_is(&t, ""));
  /* page by page */
  CHECK(sp211_track_packet(&t, &held1, now + 6) == SP211_TRACK_CHANGED_PRINTED);
  CHECK(t.printed == 1 && message_is(&t, "1 page printed."));
  CHECK(sp211_track_packet(&t, &held1, now + 10) == 0);    /* nothing new */
  CHECK(sp211_track_packet(&t, &held2, now + 13) == SP211_TRACK_CHANGED_PRINTED);
  CHECK(message_is(&t, "2 pages printed."));
  CHECK(sp211_track_tick(&t, now + 15) == 0 && t.phase == SP211_TRACK_PRINTING);
  /* released: done; its count (reset, here) is not taken */
  c = sp211_track_packet(&t, &idle, now + 17);
  CHECK((c & SP211_TRACK_CHANGED_PHASE) && (c & SP211_TRACK_CHANGED_HELD));
  CHECK(t.phase == SP211_TRACK_DONE && sp211_track_finished(&t));
  CHECK(t.printed == 2 && message_is(&t, "2 pages printed."));
  CHECK(sp211_track_reasons(&t) == 0);
  /* finished: nothing changes any more */
  CHECK(sp211_track_packet(&t, &held0, now + 20) == 0 && t.phase == SP211_TRACK_DONE);
  CHECK(sp211_track_read_failed(&t, now + 21) == 0 && t.phase == SP211_TRACK_DONE);
}

static void test_track_paper_out(void) {
  sp211_track t;
  sp211_status idle, held_paper, paper_out;
  packet(&idle, 0, 0, 0);
  packet(&held_paper, 1, 0, 0);
  memset(&paper_out, 0, sizeof paper_out);
  CHECK(sp211_decode_gdir(PAPER_OUT, 64, &paper_out));     /* captured, red LED */
  time_t now = 5000;

  sp211_track_start(&t, now);
  sp211_track_packet(&t, &idle, now);
  sp211_track_sent(&t, now + 1);
  sp211_track_packet(&t, &held_paper, now + 4);
  CHECK(!sp211_track_needs_paper(&t) && sp211_track_reasons(&t) == 0);
  /* the sheet cannot be fed, about 8 s after the job */
  int c = sp211_track_packet(&t, &paper_out, now + 9);
  CHECK(c == SP211_TRACK_CHANGED_PAPER);
  CHECK(sp211_track_needs_paper(&t));
  CHECK(sp211_track_reasons(&t) == (SP211_TRACK_MEDIA_EMPTY | SP211_TRACK_MEDIA_NEEDED));
  CHECK(message_is(&t, SP211_TRACK_MSG_NEEDS_PAPER));
  /* held for two hours: the packets keep coming, the job is not finished */
  for (time_t s = now + 12; s < now + 7200; s += 4) {
    sp211_track_read_ok(&t, s);
    CHECK(sp211_track_packet(&t, &paper_out, s) == 0);
  }
  CHECK(sp211_track_tick(&t, now + 7200) == 0);
  CHECK(t.phase == SP211_TRACK_PRINTING && sp211_track_needs_paper(&t));
  /* paper loaded, Start pressed: printing again, then released */
  CHECK(sp211_track_packet(&t, &held_paper, now + 7204) == SP211_TRACK_CHANGED_PAPER);
  CHECK(!sp211_track_needs_paper(&t) && sp211_track_reasons(&t) == 0 && message_is(&t, ""));
  CHECK(t.phase == SP211_TRACK_PRINTING);
  sp211_track_packet(&t, &idle, now + 7215);
  CHECK(t.phase == SP211_TRACK_DONE);

  /* the tray pulled out while the job prints: media-empty, and media-needed
   * since the job waits for it; out of paper but not holding a job: only
   * media-empty */
  sp211_status out_idle;
  packet(&out_idle, 0, 1, 0);
  sp211_track_start(&t, now);
  sp211_track_packet(&t, &out_idle, now);
  CHECK(sp211_track_reasons(&t) == SP211_TRACK_MEDIA_EMPTY && !sp211_track_needs_paper(&t));
  /* a job canceled or finished with no paper: media-empty stays as last seen */
  sp211_track_sent(&t, now + 1);
  sp211_track_packet(&t, &out_idle, now + 1 + SP211_TRACK_START_GRACE);
  CHECK(t.phase == SP211_TRACK_DONE && sp211_track_reasons(&t) == SP211_TRACK_MEDIA_EMPTY);
}

static void test_track_short_job(void) {
  /* printed between two packets: the printer never said it held the job */
  sp211_track t;
  sp211_status idle;
  packet(&idle, 0, 0, 0);
  time_t now = 100;
  sp211_track_start(&t, now);
  /* a packet before the end of the data does not count */
  sp211_track_packet(&t, &idle, now);
  sp211_track_sent(&t, now + 1);
  CHECK(t.phase == SP211_TRACK_PRINTING);
  CHECK(sp211_track_tick(&t, now + 1 + SP211_TRACK_START_GRACE) == 0);
  CHECK(t.phase == SP211_TRACK_PRINTING);
  /* packets saying no job: the printer may not have taken it yet */
  sp211_track_packet(&t, &idle, now + 4);
  sp211_track_packet(&t, &idle, now + 8);
  CHECK(t.phase == SP211_TRACK_PRINTING);
  sp211_track_packet(&t, &idle, now + 1 + SP211_TRACK_START_GRACE);
  CHECK(t.phase == SP211_TRACK_DONE);
  CHECK(message_is(&t, ""));
}

static void test_track_no_status(void) {
  sp211_track t;
  sp211_status held;
  packet(&held, 1, 0, 0);
  time_t now = 100;

  /* no read endpoint: every read fails; no more reads while sending, and the
   * job ends once sent, as before */
  sp211_track_start(&t, now);
  for (int i = 0; i < SP211_TRACK_MAX_FAILURES; i++) {
    CHECK(sp211_track_read_due(&t, now + 5 * i));
    CHECK(sp211_track_read_failed(&t, now + 5 * i) == 0);
  }
  CHECK(!sp211_track_read_due(&t, now + 100));
  CHECK(t.phase == SP211_TRACK_SENDING);
  sp211_track_sent(&t, now + 100);
  CHECK(t.phase == SP211_TRACK_NO_STATUS && sp211_track_finished(&t));
  CHECK(sp211_track_reasons(&t) == 0 && message_is(&t, ""));

  /* reads that get nothing: no status after SP211_TRACK_SILENCE seconds */
  sp211_track_start(&t, now);
  sp211_track_sent(&t, now);
  for (time_t s = now + 1; s < now + SP211_TRACK_SILENCE; s++) {
    sp211_track_read_ok(&t, s);
    CHECK(sp211_track_tick(&t, s) == 0);
  }
  CHECK(sp211_track_tick(&t, now + SP211_TRACK_SILENCE) == SP211_TRACK_CHANGED_PHASE);
  CHECK(t.phase == SP211_TRACK_NO_STATUS);

  /* the printer stops sending while it holds the job: the job goes on
   * waiting, however long; it is never taken as printed */
  sp211_track_start(&t, now);
  sp211_track_sent(&t, now);
  sp211_track_packet(&t, &held, now + 3);
  CHECK(sp211_track_tick(&t, now + 3 + SP211_TRACK_SILENCE - 1) == 0);
  CHECK(!sp211_track_silent(&t, now + 3 + SP211_TRACK_SILENCE - 1));
  CHECK(sp211_track_tick(&t, now + 3 + SP211_TRACK_SILENCE) == 0);
  CHECK(t.phase == SP211_TRACK_PRINTING && sp211_track_silent(&t, now + 3 + SP211_TRACK_SILENCE));
  /* reads that get nothing, as usb_read() returns after an error that is
   * not "no device" */
  for (time_t s = now + 40; s < now + 86400; s += 60) {
    sp211_track_read_ok(&t, s);
    CHECK(sp211_track_tick(&t, s) == 0);
  }
  CHECK(t.phase == SP211_TRACK_PRINTING && !sp211_track_finished(&t) && t.held);
  /* a packet again: no longer silent, and released by the next one */
  sp211_track_packet(&t, &held, now + 86400);
  CHECK(!sp211_track_silent(&t, now + 86401));
  sp211_status idle;
  packet(&idle, 0, 0, 0);
  CHECK(sp211_track_packet(&t, &idle, now + 86404) & SP211_TRACK_CHANGED_PHASE);
  CHECK(t.phase == SP211_TRACK_DONE && !sp211_track_failed(&t));

  /* time 0 is a time like any other (a clock counted from boot) */
  sp211_track_start(&t, 0);
  CHECK(sp211_track_read_due(&t, 0));
  sp211_track_read_ok(&t, 0);
  CHECK(!sp211_track_read_due(&t, 1));
  CHECK(sp211_track_read_due(&t, SP211_TRACK_SEND_READ_EVERY));

  /* failed reads before any packet, after the data: no status, not lost */
  sp211_track_start(&t, now);
  sp211_track_sent(&t, now);
  for (int i = 0; i < SP211_TRACK_MAX_FAILURES; i++) sp211_track_read_failed(&t, now + i);
  CHECK(t.phase == SP211_TRACK_NO_STATUS);
}

static void test_track_lost(void) {
  sp211_track t;
  sp211_status paper_out;
  CHECK(sp211_decode_gdir(PAPER_OUT, 64, &paper_out));
  time_t now = 100;
  sp211_track_start(&t, now);
  sp211_track_sent(&t, now);
  sp211_track_packet(&t, &paper_out, now + 9);
  CHECK(sp211_track_needs_paper(&t));
  /* a read that fails now and then is not the end */
  sp211_track_read_failed(&t, now + 10);
  sp211_track_read_failed(&t, now + 11);
  sp211_track_read_ok(&t, now + 12);
  sp211_track_read_failed(&t, now + 13);
  sp211_track_read_failed(&t, now + 14);
  CHECK(t.phase == SP211_TRACK_PRINTING);
  /* switched off while it held the job: lost */
  CHECK(sp211_track_read_failed(&t, now + 15) == SP211_TRACK_CHANGED_PHASE);
  CHECK(t.phase == SP211_TRACK_LOST && sp211_track_finished(&t));
  CHECK(!sp211_track_needs_paper(&t) && sp211_track_reasons(&t) == 0);
  CHECK(message_is(&t, "The printer was switched off or disconnected before it had printed the job."));
  CHECK(sp211_track_failed(&t));
}

/* The service stops while the printer holds the job: aborted, not completed. */
static void test_track_stop(void) {
  sp211_track t;
  sp211_status paper_out, idle;
  CHECK(sp211_decode_gdir(PAPER_OUT, 64, &paper_out));
  packet(&idle, 0, 0, 0);
  time_t now = 100;
  sp211_track_start(&t, now);
  sp211_track_sent(&t, now);
  sp211_track_packet(&t, &paper_out, now + 4);
  CHECK(sp211_track_stop(&t) == SP211_TRACK_CHANGED_PHASE);
  CHECK(t.phase == SP211_TRACK_STOPPED && sp211_track_finished(&t) && sp211_track_failed(&t));
  CHECK(message_is(&t, SP211_TRACK_MSG_STOPPED));
  /* the tray as last reported, but nothing waits for paper any more */
  CHECK(!sp211_track_needs_paper(&t) && sp211_track_reasons(&t) == SP211_TRACK_MEDIA_EMPTY);
  /* nothing after that changes the end */
  CHECK(sp211_track_packet(&t, &idle, now + 8) == 0 && t.phase == SP211_TRACK_STOPPED);
  CHECK(sp211_track_stop(&t) == 0);

  /* while the data is sent too */
  sp211_track_start(&t, now);
  CHECK(sp211_track_stop(&t) == SP211_TRACK_CHANGED_PHASE && sp211_track_failed(&t));
  CHECK(sp211_track_sent(&t, now + 1) == 0 && t.phase == SP211_TRACK_STOPPED);

  /* a job already finished stays as it ended */
  sp211_track_start(&t, now);
  sp211_track_sent(&t, now);
  sp211_track_packet(&t, &paper_out, now + 4);
  sp211_track_packet(&t, &idle, now + 8);
  CHECK(t.phase == SP211_TRACK_DONE);
  CHECK(sp211_track_stop(&t) == 0 && t.phase == SP211_TRACK_DONE && !sp211_track_failed(&t));
}

/* The job's data could not all be sent: aborted, never completed. */
static void test_track_unsent(void) {
  sp211_track t;
  sp211_status held, idle;
  packet(&held, 1, 0, 0);
  packet(&idle, 0, 0, 0);
  time_t now = 100;
  /* no packet before the link failed: this ended as NO_STATUS, completed */
  sp211_track_start(&t, now);
  CHECK(sp211_send_end(&t, false, now) == SP211_TRACK_CHANGED_PHASE);
  CHECK(t.phase == SP211_TRACK_UNSENT && sp211_track_finished(&t) && sp211_track_failed(&t));
  CHECK(!sp211_track_read_due(&t, now + 100) && sp211_track_reasons(&t) == 0);
  CHECK(message_is(&t, SP211_TRACK_MSG_UNSENT));
  CHECK(strlen(SP211_TRACK_MSG_UNSENT) < 160); /* the buffer of the job message */
  /* nothing after that changes the end */
  CHECK(sp211_track_sent(&t, now + 1) == 0);
  for (int i = 0; i < SP211_TRACK_MAX_FAILURES; i++) sp211_track_read_failed(&t, now + 2 + i);
  CHECK(sp211_track_tick(&t, now + 3600) == 0);
  CHECK(sp211_track_packet(&t, &idle, now + 3601) == 0);
  CHECK(sp211_track_stop(&t) == 0 && sp211_track_unsent(&t) == 0);
  CHECK(t.phase == SP211_TRACK_UNSENT && sp211_track_failed(&t));

  /* a packet read between two pages said the printer holds the job */
  sp211_track_start(&t, now);
  sp211_track_packet(&t, &held, now);
  CHECK(sp211_send_end(&t, false, now + 1) == SP211_TRACK_CHANGED_PHASE);
  CHECK(t.phase == SP211_TRACK_UNSENT && !sp211_track_needs_paper(&t));

  /* only while the data is sent */
  sp211_track_start(&t, now);
  CHECK(sp211_send_end(&t, true, now) & SP211_TRACK_CHANGED_PHASE);
  CHECK(sp211_track_unsent(&t) == 0 && t.phase == SP211_TRACK_PRINTING);
  /* a job the service stop has ended stays so */
  sp211_track_start(&t, now);
  sp211_track_stop(&t);
  CHECK(sp211_send_end(&t, false, now) == 0 && t.phase == SP211_TRACK_STOPPED);
}

/* The send path, simulated: PAPPL's write buffer as device.c of 1.3.1 and
 * 1.4.13 handles it, over a link that fails after some bytes. */
#define FAKE_BUFFER 8192
typedef struct {
  unsigned char buffer[FAKE_BUFFER];
  size_t used;
  size_t wire;        /* bytes the printer has taken */
  size_t room;        /* bytes the link takes before it fails */
  int outages;        /* failed transfers before the link works again; -1: never */
  size_t max_sent;    /* bytes one transfer takes at most */
  int empty;          /* zero-length transfers asked */
  bool lost;
} fake_device;

static bool fake_transfer(void *ctx, const unsigned char *data, int len, int *sent) {
  fake_device *d = ctx;
  (void)data;
  if (len <= 0) d->empty++;
  size_t n = (size_t)len < d->max_sent ? (size_t)len : d->max_sent;
  if (n > d->room) n = d->room;
  if (!n && d->outages) {
    if (d->outages > 0 && !--d->outages) d->room = (size_t)-1;
    return false;
  }
  d->room -= n;
  d->wire += n;
  *sent = (int)n;
  return true;
}

static ssize_t fake_pappl_write_cb(fake_device *d, const void *data, size_t n) {
  return sp211_send_transfers(fake_transfer, d, data, n, &d->lost);
}

/* papplDeviceFlush(): the result is dropped, the buffer emptied */
static void fake_flush(fake_device *d) {
  if (d->used) {
    (void)fake_pappl_write_cb(d, d->buffer, d->used);
    d->used = 0;
  }
}

static ssize_t fake_write(fake_device *d, const void *data, size_t n) {
  if (d->used + n > FAKE_BUFFER && d->used) {
    if (fake_pappl_write_cb(d, d->buffer, d->used) < 0) return -1;
    d->used = 0;
  }
  if (n < FAKE_BUFFER) {
    memcpy(d->buffer + d->used, data, n);
    d->used += n;
    return (ssize_t)n;
  }
  return fake_pappl_write_cb(d, data, n);
}

static void fake_init(fake_device *d, size_t room) {
  memset(d, 0, sizeof *d);
  d->room = room;
  d->outages = -1;
  d->max_sent = (size_t)-1;
}

/* The end of a job as follow_to_end() does it: flush, then the check
 * (sp211_usbdev_flush()), then the tracking, with a printer that sends no
 * status. Returns true when the job is completed. */
static bool fake_job_end(fake_device *d, bool written) {
  sp211_track t;
  sp211_track_start(&t, 0);
  bool delivered = false;
  if (written) {
    fake_flush(d);
    delivered = !d->lost;
  }
  sp211_send_end(&t, delivered, 1);
  for (int i = 0; i < SP211_TRACK_MAX_FAILURES; i++) sp211_track_read_failed(&t, 2 + i);
  CHECK(sp211_track_finished(&t));
  CHECK(t.phase == (delivered ? SP211_TRACK_NO_STATUS : SP211_TRACK_UNSENT));
  return written && !sp211_track_failed(&t);
}

static void test_send_path(void) {
  static unsigned char data[200000];
  fake_device d;

  /* a short job stays in the buffer: nothing fails before the last flush */
  fake_init(&d, (size_t)-1);
  CHECK(fake_write(&d, data, 2048) == 2048 && fake_write(&d, data, 1000) == 1000);
  CHECK(d.wire == 0);
  CHECK(fake_job_end(&d, true) && d.wire == 3048 && !d.lost);

  /* the link is down at the last flush, which says nothing: aborted */
  fake_init(&d, 0);
  CHECK(fake_write(&d, data, 3048) == 3048);
  CHECK(!fake_job_end(&d, true) && d.lost && d.wire == 0 && d.used == 0);

  /* it drops in the middle of the last flush */
  fake_init(&d, 1000);
  fake_write(&d, data, 3048);
  CHECK(!fake_job_end(&d, true) && d.wire == 1000);

  /* the flush PAPPL makes before a read, between two pages: it fails, the
   * data is gone, and the link works again for the rest of the job */
  fake_init(&d, 0);
  d.outages = 1;
  fake_write(&d, data, 3048);
  fake_flush(&d);
  CHECK(fake_write(&d, data, 2048) == 2048);
  CHECK(!fake_job_end(&d, true) && d.wire == 2048);

  /* making room, PAPPL takes a flush sent in part for a success */
  fake_init(&d, 4096);
  d.outages = 1;
  for (int i = 0; i < 4; i++) CHECK(fake_write(&d, data, 2048) == 2048);
  CHECK(fake_write(&d, data, 2048) == 2048 && d.lost); /* no error seen here */
  CHECK(!fake_job_end(&d, true));

  /* a write that fails outright: the job's data was not sent */
  fake_init(&d, 0);
  for (int i = 0; i < 4; i++) CHECK(fake_write(&d, data, 2048) == 2048);
  CHECK(fake_write(&d, data, 2048) == -1);
  CHECK(!fake_job_end(&d, false));

  /* a large write, as for a job in the printer's own format: cut into
   * transfers, short ones included, none of zero length */
  fake_init(&d, (size_t)-1);
  d.max_sent = 4000;
  CHECK(fake_write(&d, data, sizeof data) == (ssize_t)sizeof data);
  CHECK(fake_job_end(&d, true) && d.wire == sizeof data && d.empty == 0);
  fake_init(&d, 70000);
  CHECK(fake_write(&d, data, sizeof data) == 70000 && d.lost);
  bool lost = false;
  CHECK(sp211_send_transfers(fake_transfer, &d, data, 0, &lost) == 0 && !lost && d.empty == 0);
}

/* PAPPL's state file after a stop (sp211_restart.h). */
static int fixed_line_is(const char *in, bool changed, const char *want) {
  char line[512];
  snprintf(line, sizeof line, "%s", in);
  return sp211_restart_fix_job_line(line) == changed && !strcmp(line, want);
}

static void test_restart_job_line(void) {
  /* as papplSystemSaveState() writes a job: every value quoted */
  CHECK(fixed_line_is("Job id=\"3\" name=\"a.pdf\" username=\"leo\" format=\"application/pdf\" "
                      "filename=\"/var/spool/x/p00001j00000003-a.pdf\" state=\"5\" impressions=\"2\"\n",
                      true,
                      "Job id=\"3\" name=\"a.pdf\" username=\"leo\" format=\"application/pdf\" "
                      "filename=\"/var/spool/x/p00001j00000003-a.pdf\" state=\"8\" impressions=\"2\"\n"));
  /* the last value of the line */
  CHECK(fixed_line_is("Job id=\"4\" state=\"5\"", true, "Job id=\"4\" state=\"8\""));
  /* pending, held, completed: left as they are */
  CHECK(fixed_line_is("Job id=\"5\" state=\"3\"\n", false, "Job id=\"5\" state=\"3\"\n"));
  CHECK(fixed_line_is("Job id=\"5\" state=\"4\"\n", false, "Job id=\"5\" state=\"4\"\n"));
  CHECK(fixed_line_is("Job id=\"5\" state=\"9\"\n", false, "Job id=\"5\" state=\"9\"\n"));
  /* other keys that hold a 5 */
  CHECK(fixed_line_is("Job id=\"5\" state_reasons=\"5\" impressions=\"5\" state=\"3\"", false,
                      "Job id=\"5\" state_reasons=\"5\" impressions=\"5\" state=\"3\""));
  /* "state=\"5\"" inside a value is not the job's state */
  CHECK(fixed_line_is("Job id=\"6\" name=\"x state=\\\"5\\\" y\" state=\"3\"", false,
                      "Job id=\"6\" name=\"x state=\\\"5\\\" y\" state=\"3\""));
  CHECK(fixed_line_is("Job id=\"6\" name=\" state=\\\"5\\\"\\\\\" state=\"5\"", true,
                      "Job id=\"6\" name=\" state=\\\"5\\\"\\\\\" state=\"8\""));
  /* a value without quotes, as cupsParseOptions() also reads it */
  CHECK(fixed_line_is("Job id=7 state=5\n", true, "Job id=7 state=8\n"));
  CHECK(fixed_line_is("Job id=7 state=55\n", false, "Job id=7 state=55\n"));
  /* not a job */
  CHECK(fixed_line_is("<Printer id=\"1\" name=\"SP211\" state=\"5\">", false,
                      "<Printer id=\"1\" name=\"SP211\" state=\"5\">"));
  CHECK(fixed_line_is("Jobs state=\"5\"", false, "Jobs state=\"5\""));
  CHECK(fixed_line_is("NextJobId 6", false, "NextJobId 6"));
  CHECK(fixed_line_is("", false, ""));
  /* a line cut short */
  CHECK(fixed_line_is("Job id=\"8\" name=\"abc", false, "Job id=\"8\" name=\"abc"));
  CHECK(fixed_line_is("Job id=\"8\" state=", false, "Job id=\"8\" state="));
}

static void write_file(const char *path, const char *text) {
  FILE *f = fopen(path, "w");
  CHECK(f != NULL);
  if (!f) return;
  fputs(text, f);
  fclose(f);
}

static int file_is(const char *path, const char *want) {
  char buf[2048];
  FILE *f = fopen(path, "r");
  if (!f) return 0;
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[n] = '\0';
  return !strcmp(buf, want);
}

/* Run from the top of the repository, as "make test" does: the files go in
 * build/. */
static void test_restart_file(void) {
  const char *path = "build/test_restart.state";
  static const char before[] =
      "DNSSDName \"SP 211 Printer App\"\n"
      "<Printer id=\"1\" name=\"SP211\" state=\"3\">\n"
      "Job id=\"1\" name=\"a\" state=\"9\"\n"
      "Job id=\"2\" name=\"b\" state=\"5\"\n"
      "Job id=\"3\" name=\"c\" state=\"3\"\n"
      "</Printer>\n";
  static const char after[] =
      "DNSSDName \"SP 211 Printer App\"\n"
      "<Printer id=\"1\" name=\"SP211\" state=\"3\">\n"
      "Job id=\"1\" name=\"a\" state=\"9\"\n"
      "Job id=\"2\" name=\"b\" state=\"8\"\n"
      "Job id=\"3\" name=\"c\" state=\"3\"\n"
      "</Printer>\n";
  remove(path);
  CHECK(sp211_restart_fix_state_file(path) == 0); /* no file yet */
  write_file(path, before);
  CHECK(sp211_restart_fix_state_file(path) == 1);
  CHECK(file_is(path, after));
  CHECK(sp211_restart_fix_state_file(path) == 0); /* nothing left to change */
  CHECK(file_is(path, after));
  /* no newline at the end, two jobs */
  write_file(path, "Job id=\"1\" state=\"5\"\nJob id=\"2\" state=\"5\"");
  CHECK(sp211_restart_fix_state_file(path) == 2);
  CHECK(file_is(path, "Job id=\"1\" state=\"8\"\nJob id=\"2\" state=\"8\""));
  remove(path);
  CHECK(sp211_restart_fix_state_file("build/no-such-dir/x.state") == 0);

  char marker[64];
  sp211_restart_marker_path("/var/lib/sp211-printer-app/sp211-printer-app.state", marker, sizeof marker);
  CHECK(!strcmp(marker, "/var/lib/sp211-printer-app/sp211-printer-app.state.resume"));

  /* the queue is stopped only when other jobs wait, and not twice */
  CHECK(!sp211_restart_hold_queue(1, false)); /* the ending job alone */
  CHECK(sp211_restart_hold_queue(2, false));
  CHECK(!sp211_restart_hold_queue(2, true));
  CHECK(!sp211_restart_hold_queue(0, false));
}

/* The queue stopped while the printer cannot be reached, across restarts. */
static sp211_offline_action offline_step(bool held, sp211_queue_state queue, bool online,
                                         int offline_reads) {
  sp211_offline_input in = {.held = held, .queue = queue, .read = true, .online = online,
                            .offline_reads = offline_reads};
  return sp211_restart_offline_step(&in);
}

static void test_offline_queue(void) {
  /* two failed reads stop an idle queue, one does not */
  CHECK(offline_step(false, SP211_QUEUE_IDLE, false, 1) == SP211_OFFLINE_NONE);
  CHECK(offline_step(false, SP211_QUEUE_IDLE, false, 2) == SP211_OFFLINE_STOP);
  CHECK(offline_step(false, SP211_QUEUE_PROCESSING, false, 2) == SP211_OFFLINE_NONE);
  CHECK(offline_step(false, SP211_QUEUE_IDLE, true, 0) == SP211_OFFLINE_NONE);

  /* stopped by the application, then a restart with the printer there: the
   * queue is resumed, whether PAPPL loads it stopped (1.4.13) or idle
   * (1.3.1) */
  CHECK(offline_step(true, SP211_QUEUE_STOPPED, true, 0) == SP211_OFFLINE_RESUME);
  CHECK(offline_step(true, SP211_QUEUE_IDLE, true, 0) == SP211_OFFLINE_RESUME);

  /* a stop made by a person is never lifted */
  CHECK(offline_step(false, SP211_QUEUE_STOPPED, true, 0) == SP211_OFFLINE_NONE);
  CHECK(offline_step(false, SP211_QUEUE_STOPPED, false, 1) == SP211_OFFLINE_NONE);
  CHECK(offline_step(false, SP211_QUEUE_STOPPED, false, 5) == SP211_OFFLINE_NONE);

  /* the printer is not there: no resume; a queue loaded idle is stopped
   * again at once */
  CHECK(offline_step(true, SP211_QUEUE_STOPPED, false, 1) == SP211_OFFLINE_NONE);
  CHECK(offline_step(true, SP211_QUEUE_STOPPED, false, 9) == SP211_OFFLINE_NONE);
  CHECK(offline_step(true, SP211_QUEUE_IDLE, false, 1) == SP211_OFFLINE_STOP);

  /* nothing is resumed before the printer has been read, or while stopping */
  sp211_offline_input in = {.held = true, .queue = SP211_QUEUE_STOPPED};
  CHECK(sp211_restart_offline_step(&in) == SP211_OFFLINE_NONE);
  in.queue = SP211_QUEUE_IDLE;
  CHECK(sp211_restart_offline_step(&in) == SP211_OFFLINE_NONE);
  in.read = in.online = in.stopping = true;
  CHECK(sp211_restart_offline_step(&in) == SP211_OFFLINE_NONE);

  /* resumed by someone else and processing: a stop made during that job is
   * theirs */
  CHECK(offline_step(true, SP211_QUEUE_PROCESSING, false, 2) == SP211_OFFLINE_FORGET);
  CHECK(offline_step(true, SP211_QUEUE_PROCESSING, true, 0) == SP211_OFFLINE_FORGET);
}

/* One tick on a held queue, with its pending stop. */
static sp211_offline_action pending_tick(sp211_pending_stop *stop, sp211_queue_state queue,
                                         int processing_job, bool job_waiting, bool online) {
  sp211_offline_input in = {.held = true, .queue = queue, .job_processing = processing_job != 0,
                            .read = true, .online = online, .offline_reads = online ? 0 : 2};
  in.lifted = sp211_restart_follow_stop(stop, queue, processing_job, job_waiting);
  in.stop_pending = stop->on;
  return sp211_restart_offline_step(&in);
}

/* A job that starts as the application stops the queue: the stop is pending. */
static void test_pending_stop(void) {
  /* no job: the stop takes effect at once, whatever waits */
  sp211_pending_stop stop = {.on = true};
  CHECK(!sp211_restart_follow_stop(&stop, SP211_QUEUE_STOPPED, 0, true));
  CHECK(!stop.on);

  /* the job prints: the queue stays held and is left alone; once it has ended
   * and the queue is stopped, it is resumed when the printer answers */
  stop = (sp211_pending_stop){.on = true};
  CHECK(pending_tick(&stop, SP211_QUEUE_PROCESSING, 7, false, false) == SP211_OFFLINE_NONE);
  CHECK(pending_tick(&stop, SP211_QUEUE_PROCESSING, 7, false, true) == SP211_OFFLINE_NONE);
  CHECK(stop.on && stop.job == 7);
  /* the job's filter has failed, PAPPL has yet to end the job */
  CHECK(pending_tick(&stop, SP211_QUEUE_PROCESSING, 0, false, true) == SP211_OFFLINE_NONE);
  CHECK(stop.on);
  CHECK(pending_tick(&stop, SP211_QUEUE_STOPPED, 0, false, true) == SP211_OFFLINE_RESUME);
  CHECK(!stop.on);

  /* the device cannot be opened: the queue shows stopped with the job
   * processing, which ends nothing; nor does the open that succeeds */
  stop = (sp211_pending_stop){.on = true};
  CHECK(pending_tick(&stop, SP211_QUEUE_STOPPED, 7, false, true) == SP211_OFFLINE_NONE);
  CHECK(stop.on);
  CHECK(pending_tick(&stop, SP211_QUEUE_PROCESSING, 7, false, true) == SP211_OFFLINE_NONE);
  CHECK(pending_tick(&stop, SP211_QUEUE_STOPPED, 0, false, false) == SP211_OFFLINE_NONE);
  CHECK(!stop.on);
  CHECK(pending_tick(&stop, SP211_QUEUE_STOPPED, 0, true, true) == SP211_OFFLINE_RESUME);

  /* PAPPL 1.4.13, before the job's thread has started: idle, job pending */
  stop = (sp211_pending_stop){.on = true};
  CHECK(pending_tick(&stop, SP211_QUEUE_IDLE, 0, true, false) == SP211_OFFLINE_NONE);
  CHECK(pending_tick(&stop, SP211_QUEUE_IDLE, 0, true, true) == SP211_OFFLINE_NONE);
  CHECK(stop.on && !stop.job);

  /* resumed by someone else during the job, then another job starts: the
   * queue is forgotten, so that their next stop stays */
  stop = (sp211_pending_stop){.on = true, .job = 7};
  CHECK(pending_tick(&stop, SP211_QUEUE_IDLE, 7, true, false) == SP211_OFFLINE_NONE);
  CHECK(pending_tick(&stop, SP211_QUEUE_PROCESSING, 8, false, false) == SP211_OFFLINE_FORGET);
  CHECK(!stop.on);

  /* resumed by someone else, nothing left to print: any idle queue again */
  stop = (sp211_pending_stop){.on = true, .job = 7};
  CHECK(pending_tick(&stop, SP211_QUEUE_IDLE, 0, false, false) == SP211_OFFLINE_STOP);
  CHECK(!stop.on);

  /* with no pending stop, a job processing means that someone else resumed the
   * queue, whatever its state shows: nothing is resumed during a job */
  stop = (sp211_pending_stop){.on = false};
  CHECK(pending_tick(&stop, SP211_QUEUE_PROCESSING, 7, false, true) == SP211_OFFLINE_FORGET);
  CHECK(pending_tick(&stop, SP211_QUEUE_STOPPED, 7, false, true) == SP211_OFFLINE_FORGET);
  CHECK(pending_tick(&stop, SP211_QUEUE_IDLE, 7, false, false) == SP211_OFFLINE_FORGET);
}

/* The marker that keeps "stopped by the application" across a restart. */
static void test_offline_marker(void) {
  const char *state_file = "build/test_offline.state";
  char marker[64];
  sp211_restart_offline_path(state_file, marker, sizeof marker);
  CHECK(!strcmp(marker, "build/test_offline.state.offline"));
  remove(marker);
  CHECK(!sp211_restart_has_marker(marker)); /* a stop by a person leaves none */
  CHECK(sp211_restart_set_marker(marker, true));
  CHECK(sp211_restart_has_marker(marker)); /* read back at the next start */
  CHECK(sp211_restart_set_marker(marker, true));
  CHECK(sp211_restart_set_marker(marker, false));
  CHECK(!sp211_restart_has_marker(marker));
  CHECK(sp211_restart_set_marker(marker, false)); /* already gone */
  CHECK(!sp211_restart_set_marker("build/no-such-dir/x.offline", true));
}

typedef struct {
  sp211_track *t;
  time_t now;
  int changed;
} feed_t;
static void feed_track(const sp211_status *st, void *arg) {
  feed_t *f = arg;
  f->changed |= sp211_track_packet(f->t, st, f->now);
}

static void test_track_stream(void) {
  /* packets split across reads, as the printer application reads them */
  sp211_track t;
  sp211_stream s = {0};
  feed_t f = {&t, 50, 0};
  sp211_track_start(&t, 50);
  sp211_track_sent(&t, 50);
  CHECK(sp211_stream_feed(&s, PAPER_OUT, 40, feed_track, &f) == 0);
  f.now = 51;
  CHECK(sp211_stream_feed(&s, PAPER_OUT + 40, 24, feed_track, &f) == 1);
  CHECK(sp211_track_needs_paper(&t) && (f.changed & SP211_TRACK_CHANGED_PAPER));
  f.changed = 0;
  unsigned char two[128];
  memcpy(two, PAPER_OUT, 64);
  memcpy(two + 64, IDLE, 64);
  f.now = 60;
  CHECK(sp211_stream_feed(&s, two, sizeof two, feed_track, &f) == 2);
  CHECK(t.phase == SP211_TRACK_DONE && (f.changed & SP211_TRACK_CHANGED_PHASE));
}

static void test_track_message_size(void) {
  sp211_track t;
  sp211_status held;
  packet(&held, 1, 0, 12);
  sp211_track_start(&t, 1);
  sp211_track_packet(&t, &held, 1);
  char small[6];
  CHECK(!strcmp(sp211_track_message(&t, small, sizeof small), "12 pa"));
  CHECK(sp211_track_message(&t, small, 0) == small);
}

/* The state fields that come from the tracking (docs/MQTT.md, State). */
static void test_state_paper(void) {
  sp211_app_status st = {.toner_percent = -1};
  sp211_buf b = {0};
  sp211_state_paper(&b, &st);
  CHECK(!strcmp(sp211_buf_text(&b), ",\"paper\":\"unknown\",\"held\":false"));
  sp211_buf_free(&b);
  CHECK(!strcmp(sp211_state_message(&st), ""));

  st.have_paper = true;
  sp211_state_paper(&b, &st);
  CHECK(!strcmp(sp211_buf_text(&b), ",\"paper\":\"ok\",\"held\":false"));
  sp211_buf_free(&b);

  st.paper_out = true;
  st.job_held = true;
  st.needs_paper = true;
  sp211_state_paper(&b, &st);
  CHECK(!strcmp(sp211_buf_text(&b), ",\"paper\":\"empty\",\"held\":true"));
  sp211_buf_free(&b);
  CHECK(!strcmp(sp211_state_message(&st), SP211_TRACK_MSG_NEEDS_PAPER));

  /* pages printed: only for the job followed, once the printer said */
  sp211_state_job_printed(&b, &st, 12);
  CHECK(!strcmp(sp211_buf_text(&b), ",\"printed\":null"));
  sp211_buf_free(&b);
  st.tracked_job = 12;
  sp211_state_job_printed(&b, &st, 12);
  CHECK(!strcmp(sp211_buf_text(&b), ",\"printed\":null"));
  sp211_buf_free(&b);
  st.have_printed = true;
  st.printed = 3;
  sp211_state_job_printed(&b, &st, 12);
  CHECK(!strcmp(sp211_buf_text(&b), ",\"printed\":3"));
  sp211_buf_free(&b);
  sp211_state_job_printed(&b, &st, 13);
  CHECK(!strcmp(sp211_buf_text(&b), ",\"printed\":null"));
  sp211_buf_free(&b);
  st.tracked_job = 0;
  sp211_state_job_printed(&b, &st, 0);
  CHECK(!strcmp(sp211_buf_text(&b), ",\"printed\":null"));
  sp211_buf_free(&b);
}

/* Auto power off waits for a job the printer holds. */
static void test_power_held(void) {
  CHECK(!sp211_power_busy(0, false, false));
  CHECK(sp211_power_busy(1, false, false));
  CHECK(sp211_power_busy(0, true, false));
  CHECK(sp211_power_busy(0, false, true));

  sp211_power p;
  time_t t = 2000000;
  sp211_power_init(&p);
  sp211_power_set(&p, true, t);
  /* the printer holds a job without paper for two hours: never off */
  for (time_t s = t; s <= t + 7200; s += 60) {
    bool busy = sp211_power_busy(0, false, true);
    CHECK(!sp211_power_step(&p, true, busy, s) && p.on);
    CHECK(sp211_power_off_at(&p, busy) == 0);
  }
  /* released: the delay starts then */
  CHECK(!sp211_power_step(&p, true, sp211_power_busy(0, false, false), t + 7300) && p.on);
  CHECK(sp211_power_off_at(&p, false) == t + 7300 + 15 * 60);
  CHECK(sp211_power_step(&p, true, false, t + 7300 + 15 * 60) && !p.on);
}

int main(void) {
  from_hex(IDLE_HEX, IDLE, 64);
  from_hex(PAPER_OUT_HEX, PAPER_OUT, 64);
  test_decode();
  test_stream();
  test_counters();
  test_uri_serial();
  test_internal_page();
  test_json();
  test_json_strings();
  test_json_objects();
  test_state();
  test_power();
  test_broker();
  test_config_values();
  test_default_file();
  test_mqtt_settings_path();
  test_toner_save();
  test_raster_layout();
  test_page_numbers();
  test_copies();
  test_announced_resolutions();
  test_track_decode();
  test_track_normal();
  test_track_paper_out();
  test_track_short_job();
  test_track_no_status();
  test_track_lost();
  test_track_stop();
  test_track_unsent();
  test_send_path();
  test_restart_job_line();
  test_restart_file();
  test_offline_queue();
  test_pending_stop();
  test_offline_marker();
  test_track_stream();
  test_track_message_size();
  test_state_paper();
  test_power_held();
  printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
