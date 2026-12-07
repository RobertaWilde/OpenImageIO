#!/usr/bin/env python

# Copyright Contributors to the OpenImageIO project.
# SPDX-License-Identifier: Apache-2.0
# https://github.com/AcademySoftwareFoundation/OpenImageIO

# Exercise the metadata backward-compatibility reader and its report.
# The fixture is written by the "new version" (oiiotool) with exactly the
# four boundary cases: an unknown field, type mismatches (including an
# unconvertible one that degrades), a required field that was deleted, and a
# nested GPS structure whose shape changed from float[3] to scalar float.

command += oiiotool(
    "--pattern constant:color=0.25,0.5,0.75 8x8 3 -d uint8 "
    "--attrib Artist 12345 "
    "--sattrib Orientation 6 "
    "--attrib Compat:Ratio 72 "
    "--sattrib Model normal "
    "--attrib:type=float GPS:Latitude 31.5 "
    "--attrib Future:NewField new-metadata "
    "--nosoftwareattrib "
    "-o compat-sample.exr")

command += run_app(
    "iinfo --compat --compat-schema src/compat-schema.tsv "
    "compat-sample.exr")

command += run_app(
    "iinfo --compat-json --compat-schema src/compat-schema.tsv "
    "compat-sample.exr")
