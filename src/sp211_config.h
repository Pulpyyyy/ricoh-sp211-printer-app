/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * sp211_config - reading the settings of /etc/default/sp211-printer-app, and
 * where the settings changed at run time are kept.
 * No dependency; tested in tests/test_status.c.
 */
#ifndef SP211_CONFIG_H
#define SP211_CONFIG_H

#include <stddef.h>

#define SP211_MQTT_PORT 1883
#define SP211_MQTTS_PORT 8883

typedef struct {
  char host[256];
  int port;
  int tls; /* MQTT over TLS (mqtts) */
} sp211_broker;

/* The broker from MQTT_HOST, MQTT_PORT and MQTT_TLS:
 *   - MQTT_HOST: a name or an IPv4 address, an IPv6 address in brackets
 *     ("[fd00::5]"), optionally with ":PORT", optionally after "mqtt://" or
 *     "mqtts://" (TLS);
 *   - MQTT_TLS: yes/no (also true/false, on/off, 1/0); wins over the scheme;
 *   - MQTT_PORT: wins over a port in MQTT_HOST;
 *   - otherwise the port is 8883 with TLS, 1883 without.
 * The environment values may be NULL. Returns 0 when MQTT_HOST is empty
 * (MQTT off), -1 when a value is not valid (*error names the variable), 1
 * on success. */
int sp211_parse_broker(const char *host_env, const char *port_env, const char *tls_env,
                       sp211_broker *b, const char **error);

/* yes/true/on/1 -> 1, no/false/off/0 -> 0, empty or NULL -> dflt,
 * anything else -> -1. Case does not matter. */
int sp211_parse_bool(const char *s, int dflt);

/* The print-quality values of IPP (RFC 8011), the same as PAPPL's and
 * libcups' ipp_quality_t. */
#define SP211_QUALITY_DRAFT 3
#define SP211_QUALITY_NORMAL 4
#define SP211_QUALITY_HIGH 5

/* Whether a job saves toner (1) or not (0):
 *   - print_quality draft: it does;
 *   - print_quality high: it does not;
 *   - otherwise (normal): job_value, the job's own "toner-save" attribute
 *     (a boolean as sp211_parse_bool() reads it), if the job has a valid one,
 *     else printer_default, the printer's setting.
 * print_quality is the job's, or the printer's print-quality-default for a
 * job that names none. job_value may be NULL. */
int sp211_toner_save(int print_quality, const char *job_value, int printer_default);

/* How a page received as a raster of xres x yres dpi is printed. The SP 211
 * prints 600 lines per inch, with 600 dots per inch across, or 1200 in its
 * 1200x600 dpi mode (the "hires" flag of the job header).
 *   - xres 600 or 1200: the dots across, unchanged;
 *   - yres 600: one raster line per printed line; 300: each raster line is
 *     printed twice; 1200: two raster lines make one printed line, with the
 *     higher ink value of the two at each dot, so that thin lines remain.
 * The margins are 12 pt on every side, as in the original driver, in raster
 * pixels. */
typedef struct {
  int hires;               /* 1200 dots per inch across */
  unsigned margin_x;       /* left and right margins, raster pixels */
  unsigned margin_y;       /* top and bottom margins, raster lines */
  unsigned repeat;         /* printed lines made from one raster line: 1 or 2 */
  unsigned merge;          /* raster lines that make one printed line: 1 or 2 */
} sp211_raster_layout;

#define SP211_MARGIN_PT 12

/* Fills *l and returns 1 for a resolution the printer can print, returns 0
 * for any other. */
int sp211_raster_layout_for(unsigned xres, unsigned yres, sp211_raster_layout *l);

/* The page number for the GDIP header of the next page of a job: 1 for the
 * first one, then 2, 3... *pages is the job's own count, 0 when it starts.
 * The number PAPPL gives the page is not used: its raster path counts from 1
 * in PAPPL 1.3.1 and from 0 in 1.4.13, and its image path gives every copy the
 * same number. */
int sp211_next_page_number(int *pages);

/* The copies field of the job header (GDIJ): the number of times the printer
 * prints the pages it receives. format is the MIME type of the job's document
 * (papplJobGetFormat()), copies the number of copies the job asks for.
 *
 * PAPPL calls the raster callbacks from two places only, in 1.3.1 and 1.4.13:
 *   - _papplJobProcessRaster() sends each page of the client's raster once, so
 *     the printer makes the copies. It only gets documents whose format is
 *     exactly image/pwg-raster or image/urf (job-ipp.c,
 *     _papplJobCopyDocumentData());
 *   - papplJobFilterImage(), behind PAPPL's JPEG and PNG filters, sends the
 *     page once for each copy. The printer must then print it once, or N copies
 *     give N x N sheets.
 * So: copies (at least 1) for those two raster formats, 1 for any other, NULL
 * included. A format we do not know can only come through a filter, and
 * filters make their copies themselves, as papplJobFilterImage() does. */
int sp211_header_copies(const char *format, int copies);

/* The resolutions announced to clients, in dots per inch, the same across and
 * down: 600, 600 and 1200. The 600 is there twice on purpose. When PAPPL picks
 * the resolution of a job itself, it takes the first entry for
 * print-quality=draft, entry number count / 2 for normal and the last one for
 * high. 1200x1200 is printed at 1200x600 (sp211_raster_layout_for()). */
#define SP211_NUM_RESOLUTIONS 3
extern const int sp211_resolutions[SP211_NUM_RESOLUTIONS];

/* The file that keeps the power settings changed over MQTT (auto on, auto off,
 * delay): sp211-mqtt.conf in the directory of the state file when the
 * "state-file" option is given, so that it lasts as long as that file does
 * (the spool directory may be in RAM); else in the spool directory; else in
 * /var/lib. state_file and spool_dir are the options, NULL when not given; an
 * empty state_file counts as not given. */
void sp211_mqtt_settings_path(const char *state_file, const char *spool_dir, char *out,
                              size_t size);

#endif
