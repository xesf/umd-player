#!/usr/bin/env python3
"""Checks that the generated Vita images match src/app/version.h and the drawing scripts.

    python3 -I tools/assets_check.py

The LiveArea background (bg.png), its template.xml (content-rev) and the manual's cover show
or follow the version, so a version bump must regenerate them:

    python3 -I tools/make_assets.py && python3 -I tools/make_manual.py

This draws everything again into a temporary folder and compares it with the files in the
tree: the PNGs by their colours, pixel by pixel, and template.xml by its text. Bytes would not
do: zlib builds compress the same picture differently, and the C library's sin and cos can
differ in the last bit between macOS and Linux, which may move a few dithered pixels by a
shade. A PNG counts as different when more than 8 pixels differ by more than 48 in a colour
channel; a changed version number changes hundreds.

Exits 1, naming the files that differ. CI runs it on every push, and tools/release.sh before
it builds, so a tag cannot ship stale images.
"""
import os
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def png_rgb(path):
    """(width, height, RGB bytes) of a PNG as make_assets.write_png writes them (8-bit
    indexed, no row filters), or None."""
    try:
        data = open(path, 'rb').read()
    except OSError:
        return None
    pos, header, palette, idat = 8, None, b'', []
    while pos + 8 <= len(data):
        length, tag = struct.unpack('>I4s', data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if tag == b'IHDR':
            header = body
        elif tag == b'PLTE':
            palette = body
        elif tag == b'IDAT':
            idat.append(body)
        pos += 12 + length
    if not header:
        return None
    w, h, depth, ctype = struct.unpack('>IIBB', header[:10])
    raw = zlib.decompress(b''.join(idat))
    if depth != 8 or ctype != 3 or len(raw) != h * (w + 1) or any(raw[y * (w + 1)] for y in range(h)):
        return None
    rgb = bytearray()
    for y in range(h):
        for i in raw[y * (w + 1) + 1:(y + 1) * (w + 1)]:
            rgb += palette[i * 3:i * 3 + 3]
    return w, h, bytes(rgb)


def png_differs(a, b):
    pa, pb = png_rgb(a), png_rgb(b)
    if not pa or not pb or pa[:2] != pb[:2]:
        return True
    if pa[2] == pb[2]:
        return False
    strong = 0
    ra, rb = pa[2], pb[2]
    for i in range(0, len(ra), 3):
        if max(abs(ra[i] - rb[i]), abs(ra[i + 1] - rb[i + 1]), abs(ra[i + 2] - rb[i + 2])) > 48:
            strong += 1
            if strong > 8:
                return True
    return False


def main():
    with tempfile.TemporaryDirectory() as tmp:
        vita, manual = os.path.join(tmp, 'vita'), os.path.join(tmp, 'manual')
        for script, out in (('make_assets.py', vita), ('make_manual.py', manual)):
            subprocess.run([sys.executable, '-I', os.path.join(HERE, script), out], check=True,
                           stdout=subprocess.DEVNULL)
        pairs = [(os.path.join(vita, 'icon0.png'), 'assets/vita/icon0.png')]
        for name in ('bg.png', 'startup.png', 'template.xml'):
            pairs.append((os.path.join(vita, 'livearea', 'contents', name), 'assets/vita/livearea/contents/' + name))
        for name in sorted(os.listdir(manual)):
            if name.endswith('.png') and name != 'manual_keys.png':
                pairs.append((os.path.join(manual, name), 'assets/vita/manual/' + name))
        pairs.append((os.path.join(manual, 'manual_keys.png'), 'assets/app/manual_keys.png'))
        stale = []
        for fresh, rel in pairs:
            tree = os.path.join(ROOT, rel)
            if rel.endswith('.png'):
                same = not png_differs(fresh, tree)
            else:
                same = os.path.exists(tree) and open(fresh, 'rb').read() == open(tree, 'rb').read()
            if not same:
                stale.append(rel)
    if stale:
        print('assets_check: out of date with src/app/version.h or the drawing scripts:')
        for rel in stale:
            print('  ' + rel)
        print('run: python3 -I tools/make_assets.py && python3 -I tools/make_manual.py, then commit')
        return 1
    print('assets_check: the Vita images match version %s' % open(
        os.path.join(ROOT, 'src', 'app', 'version.h')).read().split('"')[1])
    return 0


if __name__ == '__main__':
    sys.exit(main())
