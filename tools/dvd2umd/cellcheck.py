#!/usr/bin/env python3
"""cellcheck.py <dvd.iso> <work folder>/<clip>: checks that every DVD cell is at its place in a clip.

Decodes each cell alone, straight from the DVD image, and compares its first and last picture with
the pictures at that place in the converted video.264, both as 64x36 greys. Prints the cells that
differ. Needs ffmpeg. Interlaced cells are compared as they are, so allow a little difference.
"""
import os
import subprocess
import sys

W, H = 64, 36
SIZE = W * H


def grey(args, data=None):
    return subprocess.run(['ffmpeg', '-nostdin' if data is None else '-y', '-v', 'quiet', '-reinit_filter', '0'] + args +
                          ['-map', '0:v:0', '-an', '-sn', '-vf', 'scale=%d:%d:flags=area,format=gray' % (W, H),
                           '-fps_mode', 'passthrough', '-f', 'rawvideo', '-'], input=data, stdout=subprocess.PIPE).stdout


def diff(a, b):
    return sum(abs(x - y) for x, y in zip(a, b)) / SIZE


def main():
    iso, clip = sys.argv[1], sys.argv[2]
    lines = open(os.path.join(clip, 'cells.txt')).read().split('\n')
    cells = [tuple(int(v) for v in line.split()) for line in lines[1:] if line]
    out = grey(['-i', os.path.join(clip, 'video.264')])
    count = len(out) // SIZE
    bad, worst = 0, 0
    with open(iso, 'rb') as f:
        for i, (first, last, frame, frames) in enumerate(cells):
            f.seek(first * 2048)
            data = f.read((last + 1 - first) * 2048)
            src = grey(['-i', '-'], data)
            n = len(src) // SIZE
            a = diff(src[:SIZE], out[frame * SIZE:(frame + 1) * SIZE]) if n and frame < count else 255
            k = frame + frames - 1       # a still repeats its one picture to the cell's end
            b = diff(src[(n - 1) * SIZE:], out[k * SIZE:(k + 1) * SIZE]) if n and k < count else 255
            worst = max(worst, a, b)
            if a > 6 or b > 6:
                bad += 1
                print('cell %d (sector %d, picture %d, %d long): first differs by %.1f, last by %.1f' % (i, first, frame, frames, a, b))
    print('%s: %d cells, %d pictures, %d cells differ, worst %.1f of 255' % (clip, len(cells), count, bad, worst))
    return bad != 0


if __name__ == '__main__':
    sys.exit(main())
