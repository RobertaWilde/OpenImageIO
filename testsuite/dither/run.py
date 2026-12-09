#!/usr/bin/env python

# Copyright Contributors to the OpenImageIO project.
# SPDX-License-Identifier: Apache-2.0
# https://github.com/AcademySoftwareFoundation/OpenImageIO


# Basic test -- save with dither
command += oiiotool ("-pattern fill:left=0,0,0:right=0.0625,0.0625,0.0625 256x256 3 -d uint8 -dither -o ramp.tif")

# Regression test for a buffer copy bug
command += oiiotool ("src/copybug-input.exr -ch R -dither -d uint8 -o bad.tif")

# 16-bit RGB smooth radial gradient -> 8-bit.  Reducing bit depth without
# dithering turns the smooth sky gradient into visible concentric bands, so
# dithering is now on by default for the plain conversion (no --dither flag).
# The output must match the deterministic blue-noise dither reference.
command += oiiotool ("src/sky-rings-16.tif -d uint8 -o default-rings.tif")

# iconvert performs the high->8 conversion on the read side; it dithers by
# default as well (--no-dither restores the exact legacy rounding).
command += iconvert ("-d uint8 src/sky-rings-16.tif iconvert-rings.tif")

outputs = [ "ramp.tif", "bad.tif", "default-rings.tif", "iconvert-rings.tif" ]
