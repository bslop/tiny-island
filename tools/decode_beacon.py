#!/usr/bin/env python3
"""
decode_beacon.py - read the 68k crash beacon out of a screenshot.

startup.S's exception handler paints six longs ($820..$834: magic,
SSP, then the exception frame) as rows of 32 bit-blocks (MSB left,
white = 1) into the framebuffer, plus a red border. gpu.c's HWGPUDBG
GPU-wedge path paints a similar block (white border, magic 0xEEEE0002
+ 3 G_PC samples + progress). video.c's HWGPUDBG ISR vitals paint a
small always-on block (interrupted PC, main-loop frame counter, last
pad) every vblank, so a hang with the main loop spinning (but the ISR
still alive) is distinguishable from a hang with interrupts dead.

Reads back from a clean BigPEmu framebuffer dump (fb.png, 320x240) or
a Cam Link capture of a real CRT/upscaler (any resolution, mild scale
+ offset, no rotation) - the search auto-calibrates x-offset and
x-scale from the fixed A5A5A5A5 pattern painted as row 0 of every
beacon group, then locates every such group on screen (crash block,
GPU-wedge block, ISR vitals block might all be present at once).

Search is vectorized (numpy): one pass per candidate y tests ALL
candidate (x0, width) pairs at once, so it stays fast even over a
480-line capture. A naive per-pixel Python triple loop over the same
search space is a multi-minute hang - don't reintroduce one.

Frame layout reminder (68000): group 1/2 exceptions -> scratch $828 =
SR<<16 | PC_hi, $82C = PC_lo<<16 | ... so PC = ($828<<16 | $82C>>16).
Group 0 (bus/address error) -> $828 = FC<<16 | AddrHi, $82C = AddrLo
<<16 | IR, $830 = SR<<16 | PC_hi, $834 = PC_lo<<16 | ... Decode both
candidates; the one that lands inside the .text range is the PC.

usage: decode_beacon.py capture.png
"""
import sys
import numpy as np
from PIL import Image

CAL = 0xA5A5A5A5
MAGIC = 0xEEEE0000


def read_rows_at(lum, x0s, dxs, y):
    """Vectorized: for N candidate (x0,dx) grids, decode row y's 32
    bits at once. Returns an (N,) uint32 array of decoded values."""
    bit_idx = np.arange(32)
    xs = x0s[:, None] + dxs[:, None] * (bit_idx[None, :] + 0.45)
    xs = np.clip(xs, 0, lum.shape[1] - 1).astype(np.int32)
    vals = lum[y, xs]                       # (N, 32)
    bits = (vals > 1200).astype(np.uint32)
    packed = np.zeros(len(x0s), dtype=np.uint32)
    for b in range(32):
        packed = (packed << np.uint32(1)) | bits[:, b]
    return packed


def read_row_scalar(lum, x0, dx, y):
    bit_idx = np.arange(32)
    xs = np.clip(x0 + dx * (bit_idx + 0.45), 0, lum.shape[1] - 1).astype(int)
    bits = (lum[y, xs] > 1200).astype(np.uint32)
    v = np.uint32(0)
    for b in bits:
        v = (v << np.uint32(1)) | b
    return int(v)


def find_grid(lum):
    h, w = lum.shape
    # coarse candidate grid: x0 steps of 2, width steps of 4
    x0c = np.arange(0, w // 4, 2)
    wic = np.arange(int(w * 0.5), w, 4)
    x0g, wig = np.meshgrid(x0c, wic, indexing="ij")
    x0g = x0g.ravel().astype(np.float64)
    dxg = (wig.ravel() / 32.0)
    keep = dxg >= 4
    x0g, dxg = x0g[keep], dxg[keep]

    for y in range(2, h - 2):
        packed = read_rows_at(lum, x0g, dxg, y)
        hit = np.where(packed == CAL)[0]
        if len(hit):
            x0, dx = x0g[hit[0]], dxg[hit[0]]
            # refine locally at fine granularity around the coarse hit
            best = (x0, dx, y)
            for fx0 in np.arange(max(0, x0 - 2), x0 + 2, 0.5):
                for fdx in np.arange(dx - 2, dx + 2, 0.25):
                    if fdx < 4:
                        continue
                    if read_row_scalar(lum, fx0, fdx, y) == CAL:
                        best = (fx0, fdx, y)
                        break
            return best
    return None


def main():
    im = Image.open(sys.argv[1]).convert("RGB")
    arr = np.asarray(im, dtype=np.int32)
    lum = arr[:, :, 0] * 3 + arr[:, :, 1] * 6 + arr[:, :, 2]
    h, w = lum.shape

    found = find_grid(lum)
    if not found:
        sys.exit("no beacon found (no row decodes to A5A5A5A5)")
    x0, dx, _ = found
    pitch = 10.0 * h / 240.0

    cals = []
    for y in range(2, h - 2):
        if read_row_scalar(lum, x0, dx, y) == CAL:
            if not cals or y - cals[-1][1] > pitch * 1.5:
                cals.append([y, y])
            else:
                cals[-1][1] = y

    for band in cals:
        y0 = (band[0] + band[1]) / 2.0
        print(f"-- beacon group at y~{y0:.0f} --")
        vals = []
        for r in range(7):
            yy = int(y0 + r * pitch)
            if yy >= h:
                break
            vals.append(read_row_scalar(lum, x0, dx, yy))
            print(f"row{r} = 0x{vals[r]:08X}")
        if len(vals) >= 7 and vals[1] in (MAGIC, 0xEEEE0001, 0xEEEE0002):
            _, m, _, f0, f1, f2, f3 = vals
            if m == 0xEEEE0002:
                print(f"GPU WEDGE: G_PC samples 0x{vals[2]:08X} "
                      f"0x{f0:08X} 0x{f1:08X}, progress 0x{f2:08X}, "
                      f"spans 0x{f3:08X}")
            else:
                pc12 = ((f0 & 0xFFFF) << 16) | (f1 >> 16)
                pc0 = ((f2 & 0xFFFF) << 16) | (f3 >> 16)
                print(f"68k crash: PC(group1/2)=0x{pc12:08X} "
                      f"SR=0x{f0 >> 16:04X}; PC(group0)=0x{pc0:08X}")
        elif len(vals) >= 4:
            print(f"ISR vitals: interrupted PC=0x{vals[1]:08X} "
                  f"loop-frames=0x{vals[2]:08X} pad=0x{vals[3]:08X}")
    print("look PCs up in build/jaguar/ti.map")


if __name__ == "__main__":
    main()
