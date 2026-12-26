"""Collect the binary distribution notices from the pinned JUCE sources."""

import sys
from pathlib import Path


modules = Path(__file__).resolve().parents[1] / "external/JUCE/modules"
codecs = modules / "juce_audio_formats/codecs"
opus = codecs / "opus/opus"
graphics = modules / "juce_graphics"
images = graphics / "image_formats"
svg = graphics / "drawables/lunasvg"
pluto = svg / "plutovg"
harfbuzz = graphics / "fonts/harfbuzz"

sys.stdout.reconfigure(encoding="utf-8")
print("""Dawbox third-party notices
==========================

JUCE is copyright (c) Raw Material Software Limited. Dawbox uses JUCE
under the GNU Affero General Public License version 3 only. See LICENSE,
docs/JUCE.md and docs/JUCE.spdx.json for the terms and framework inventory.

On 2026-12-25 the Dawbox contributors adapted JUCE's macOS and Linux
WebKit integrations to use nonpersistent storage. The source archive
includes this change in cmake/PrivateWebView.cmake.

VST is a trademark of Steinberg Media Technologies GmbH.
This software is based in part on the work of the Independent JPEG Group.
This software is based in part on the work of the FreeType Team.
Portions of this software are copyright © 1996-2020 The FreeType Project
(www.freetype.org). All rights reserved.
SheenBidi is copyright (C) 2014-2025 Muhammad Tayyab Akram.
libFLAC includes code copyright (C) 2011-2025 Xiph.Org Foundation.

Additional Opus credits
Copyright (c) 2013 Jean-Marc Valin and John Ridges
Copyright (c) 2013 Parrot
Copyright (c) 2013, Koen Vos. All rights reserved.
Copyright (c) 2014 Vidyo.
Copyright (c) 2014, Cisco Systems, INC MingXiang WeiZhou MinPeng YanWang
Copyright (c) 2017 Google Inc.
Copyright (c) 2024 Arm Limited
""")


def notice(name, path, start=None, end=None):
    text = path.read_text(encoding="utf-8")
    # A few bundled libraries keep their terms in a header. Fail the
    # package if an update moves either boundary of a licence notice.
    if start is not None:
        first = text.index(start)
        text = text[first:text.index(end, first)]
    if not text.strip():
        raise ValueError(f"Empty notice in {path}")
    print(name, "-" * len(name), text.strip(), "", sep="\n")


notice("VST 3 SDK", modules / "juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt")
notice("zlib", modules / "juce_core/zip/zlib/LICENSE")
notice("libFLAC", codecs / "flac/Flac Licence.txt")
notice("libogg", codecs / "ogg/COPYING")
notice("libvorbis", codecs / "vorbis/COPYING")
notice("Opus", opus / "COPYING")
notice("Opus contributor terms", opus / "LICENSE_PLEASE_READ.txt")
notice("KISS FFT in Opus", opus / "celt/kiss_fft.c", "Copyright (c)", "*/")
notice("opusfile", codecs / "opus/opusfile/COPYING")
notice("libopusenc", codecs / "opus/libopusenc/COPYING")
notice("HarfBuzz", harfbuzz / "COPYING")
notice("HarfBuzz hash function", harfbuzz / "hb-algs.hh", "The MIT License", "*/")
notice("SheenBidi", graphics / "unicode/sheenbidi/LICENSE")
notice("LunaSVG", svg / "LICENSE")
notice("PlutoVG", pluto / "LICENSE")
notice("FreeType in PlutoVG", pluto / "source/FTL.TXT", "Legal Terms\n==", "4. Contacts\n--")
notice("stb image, image write and truetype in PlutoVG", pluto / "source/plutovg-stb-image.h",
       "ALTERNATIVE A - MIT License", "ALTERNATIVE B - Public Domain")
notice("libpng", images / "pnglib/LICENSE")
notice("Independent JPEG Group", images / "jpglib/README", "LEGAL ISSUES\n==", "REFERENCES\n==")
notice("libwebp", images / "libwebp/COPYING")
notice("libwebp patent grant", images / "libwebp/PATENTS")
