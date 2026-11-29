#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The raster types the application offers to clients. No PAPPL needed.

PAPPL 1.3.1 and 1.4.13 give the raster callbacks their own 8-bit page header
for a 1-bit page, with the packed lines unconverted: the application cannot
read such a page, so it must not offer a 1-bit type (see driver_cb() in
src/sp211-printer-app.c). That file needs PAPPL to build, so its source is
checked.
"""
import os
import re
import sys

SOURCE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src",
                      "sp211-printer-app.c")


def main():
    with open(SOURCE, encoding="utf-8") as f:
        code = re.sub(r"/\*.*?\*/", "", f.read(), flags=re.S)
    offered = re.findall(r"\braster_types\s*\|?=\s*([^;]+);", code)
    forced = re.findall(r"\bforce_raster_type\s*=\s*([^;]+);", code)
    failures = []
    if offered != ["PAPPL_PWG_RASTER_TYPE_SGRAY_8"]:
        failures.append(f"raster_types is {offered}, expected sgray_8 alone")
    if any("BLACK_1" in value for value in forced):
        failures.append("force_raster_type is black_1: PAPPL would dither "
                        "gray pages itself")
    for failure in failures:
        print(f"FAIL raster types: {failure}", file=sys.stderr)
    print(f"raster types: {len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
