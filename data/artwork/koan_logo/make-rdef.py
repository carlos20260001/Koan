#!/usr/bin/env python3
# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.
"""Writes the Koan wordmark SVGs as rdef data for Deskbar and AboutSystem.

libbe renders SVG kept in a vector_icon resource (src/libs/icon/svg), fitted
into the bitmap with its aspect ratio. rc gets no include path and the rdef
step does not depend on imported files, so the SVG text goes into the rdef
as data:

    data/artwork/koan_logo/make-rdef.py koan_logo.svg     # light background
    data/artwork/koan_logo/make-rdef.py koan_logo_dark.svg

and the output replaces the logo resources' $"..." lines in
src/apps/deskbar/icons.rdef and src/apps/aboutsystem/AboutSystem.rdef.
"""

import os
import re
import sys


def main():
    path = sys.argv[1]
    if not os.path.isabs(path):
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), path)
    with open(path, "rb") as f:
        data = f.read()
    # The comment header is for people, not for the renderer.
    data = re.sub(rb"<!--.*?-->\s*", b"", data, flags=re.S).strip()
    hex_text = data.hex().upper()
    for i in range(0, len(hex_text), 64):
        print('\t$"%s"' % hex_text[i:i + 64])


if __name__ == "__main__":
    main()
