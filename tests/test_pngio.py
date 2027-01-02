# SPDX-FileCopyrightText: 2026 Brad Barnett
#
# SPDX-License-Identifier: MIT

"""PNG round trips, sizes and times on MicroPython and CPython.

    micropython test_pngio.py [--out DIR]

Bars fixed before the first run:

- RGB565 out and back is identical (the encoder widens 5/6 bits by
  replication, the decoder truncates them back);
- GS8 decodes to the grey it was; RGB888 to its RGB565 truncation;
- MONO_HLSB decodes to black and white, with a stride, junk in the padding
  bits changing nothing;
- a stride wider than the image, and decode() at (x, y) into a bigger
  target, place pixels where they belong and touch nothing else;
- clipped RGB565 and alpha match a crop of the full decode;
- decode(alpha=) writes 255 for an opaque PNG, placed as the pixels are
  (check_pngio_pillow.py checks the transparent kinds);
- a flat 480x270 UI frame encodes to under 2 % of the stored 389 KB;
- bad arguments and bad data raise, naming the problem.

With --out, the encoded files are written there for check_pngio_pillow.py,
which decodes them with Pillow on the PC.
"""

import gc
import sys
import time

import pngio

NATIVE = sys.implementation.name != "cpython"
OUT = None
_argv = getattr(sys, "argv", [])
if "--out" in _argv:
    OUT = _argv[_argv.index("--out") + 1]


def ticks():
    try:
        return time.ticks_ms()
    except AttributeError:
        return int(time.time() * 1000)


def rgb565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def picture(w, h, kind):
    """kind: 'ui' (flat panels and a bar), 'grad' (smooth), 'noise' (worst case)."""
    buf = bytearray(w * h * 2)
    s = 12345
    for y in range(h):
        for x in range(w):
            if kind == "ui":
                v = rgb565(20, 30, 60) if y > 40 else rgb565(200, 200, 210)
                if 100 < y < 170 and (x // 40) % 3 == 0:
                    v = rgb565(255, 180, 0)
            elif kind == "grad":
                v = rgb565(x * 255 // w, y * 255 // h, (x + y) * 255 // (w + h))
            else:
                s = (s * 1103515245 + 12345) & 0x7FFFFFFF
                v = (s >> 8) & 0xFFFF
            i = 2 * (y * w + x)
            buf[i] = v & 255
            buf[i + 1] = v >> 8
    return buf


def roundtrip(buf, w, h, **kw):
    png = pngio.PngEncoder().encode(buf, w, h, **kw)
    d = pngio.PngDecoder()
    assert d.open(png) == (w, h)
    back = bytearray(w * h * 2)
    d.decode(back)
    return png, back


def expect_raises(exc, fn, text):
    try:
        fn()
    except exc as e:
        assert text in str(e), (text, str(e))
        return
    raise AssertionError("no %s (%s)" % (exc.__name__, text))


def check_clip():
    # A 32x32 two-bit palette icon with four different opacity values.
    png = bytes.fromhex(
        "89504e470d0a1a0a0000000d49484452000000200000002002030000000e149267000000"
        "0c504c5445ff404000ff400040ffffffffaf0a53890000000474524e53001f80ffb268f5"
        "110000005d49444154789c7dceb10d80300c44d1c41223305046a0b8148cc04019225730"
        "420662040a904ee074b65ef7a59353de871890c55020568f2e33918f586f556c5b21b600"
        "321307251af494be8b063d9d17251af47493120d7af237fec11743a15cce808fc9e70000"
        "000049454e44ae426082"
    )
    d = pngio.PngDecoder()
    w, h = d.open(png)
    full, full_alpha = bytearray(w * h * 2), bytearray(w * h)
    d.decode(full, alpha=full_alpha)
    assert set(full_alpha) == {0, 31, 128, 255}

    for stride, size, x, y in (
        (480, 480 * 17, 0, 10),
        (480, 480 * 17, 0, -10),
        (480, 480 * 17, 470, -10),
        (480, 480 * 17, -3, 10),
        (13, 13 * 3 + 5, -3, -2),
        (13, 13 * 3 + 5, 6, 1),
        (13, 13 * 3, sys.maxsize, 0),
        (13, 13 * 3, 0, -sys.maxsize),
    ):
        target = bytearray(b"\x55" * (size * 2 + (size % stride != 0)))
        alpha = bytearray(b"\x5a" * (size + 3))
        want, want_alpha = bytearray(target), bytearray(alpha)
        for i in range(size):
            dst_y, dst_x = divmod(i, stride)
            if x <= dst_x < x + w and y <= dst_y < y + h:
                src = (dst_y - y) * w + dst_x - x
                want[2 * i:2 * i + 2] = full[2 * src:2 * src + 2]
                want_alpha[i] = full_alpha[src]
        print("decode 32x32 at (%d, %d) into stride %d, %d target pixels" % (x, y, stride, size))
        d.open(png)
        d.decode(target, x, y, stride=stride, alpha=alpha)
        assert target == want and alpha == want_alpha, (x, y, stride, size)
    print("clipped RGB565 and alpha match the full decode")


def check_window(png):
    d = pngio.PngDecoder(reuse_window=True)
    w, h = d.open(png)
    target = bytearray(w * h * 2)
    gc.collect()
    gc.disable()
    try:
        before = gc.mem_alloc()
        d.decode(target)
        window = gc.mem_alloc() - before
        assert 32768 <= window < 32768 + 4096, window
        expected = bytes(target)
        before = gc.mem_alloc()
        for _ in range(8):
            target[0] ^= 255
            d.open(png)
            d.decode(target)
            assert target == expected
        growth = gc.mem_alloc() - before
        assert growth < 4096, growth
    finally:
        gc.enable()
    print("inflate window kept %d bytes; 8 subsequent decodes grew heap by %d bytes" % (window, growth))


def check_decode_claim(png):
    d = pngio.PngDecoder(reuse_window=True)
    w, h = d.open(png)
    want = bytearray(w * h * 2)
    d.decode(want)
    target = bytearray(len(want))

    class Reenter:
        def __init__(self, value, next_png=None):
            self.value = value
            self.next_png = next_png

        def __int__(self):
            expect_raises(RuntimeError, lambda: d.decode(target), "without open")
            if self.next_png is not None:
                d.open(self.next_png)
            return self.value

    for arg, value in (("stride", w), ("x", 0), ("y", 0)):
        d.open(png)
        target[0] ^= 255
        d.decode(target, **{arg: Reenter(value)})
        assert target == want
    dot = pngio.PngEncoder().encode(b"\xff\xff", 1, 1)
    d.open(png)
    target[0] ^= 255
    d.decode(target, stride=Reenter(w, dot))
    assert target == want
    pixel = bytearray(2)
    d.decode(pixel)
    assert pixel == b"\xff\xff"
    print("argument conversion cannot take the current image and can open the next one")


def check_bad_window_header(png):
    broken = bytearray(png)
    broken[png.find(b"IDAT") + 4] = 0
    d = pngio.PngDecoder(reuse_window=True)
    w, h = d.open(broken)
    target = bytearray(w * h * 2)
    gc.collect()
    gc.disable()
    try:
        before = gc.mem_alloc()
        expect_raises(ValueError, lambda: d.decode(target), "no zlib header")
        growth = gc.mem_alloc() - before
        assert growth < 4096, growth
    finally:
        gc.enable()
    print("invalid zlib header kept no inflate window")


def check_decode_overflow(png, arg):
    d = pngio.PngDecoder()
    w, h = d.open(png)
    pixels, opacity = b"\x55" * (w * h * 2), b"\x5a" * (w * h)
    target, alpha = bytearray(pixels), bytearray(opacity)
    for value in (1 << 64, (1 << 64) + 1, -(1 << 64)):
        d.open(png)
        try:
            d.decode(target, alpha=alpha, **{arg: value})
        except OverflowError:
            assert target == pixels and alpha == opacity, arg
        else:
            raise AssertionError("%s=%d did not raise OverflowError" % (arg, value))
    print("%s overflow raises before writing RGB565 or alpha" % arg)


def check_decode_memory_retry(png, expected):
    d = pngio.PngDecoder(reuse_window=True)
    w, h = d.open(png)
    target = bytearray(w * h * 2)
    decode = d.decode
    gc.collect()
    block_size = 16 * 1024
    blocks = [None] * (gc.mem_free() // block_size + 1)
    try:
        try:
            for i in range(len(blocks)):
                blocks[i] = bytearray(block_size)
        except MemoryError:
            pass
        # 16 KiB blocks exhaust the space for a fresh 32 KiB window.
        try:
            decode(target)
        except MemoryError:
            pass
        else:
            raise AssertionError("decode succeeded under heap pressure")
    finally:
        blocks = None
        gc.collect()
    decode(target)
    assert target == expected
    print("decode retried after MemoryError without another open")


def main():
    t0 = ticks()
    print("== 1. RGB565 out and back")
    for w, h, kind in ((480, 270, "ui"), (64, 48, "grad"), (37, 11, "noise"), (1, 1, "grad")):
        buf = picture(w, h, kind)
        png, back = roundtrip(buf, w, h)
        assert back == buf, (w, h, kind)
        print("%dx%d %s: identical, %d bytes (stored would be %d)" % (w, h, kind, len(png), h * (1 + 3 * w) + 57))
        if OUT:
            with open("%s/rt_%s_%dx%d.png" % (OUT, kind, w, h), "wb") as f:
                f.write(png)
            with open("%s/rt_%s_%dx%d.raw" % (OUT, kind, w, h), "wb") as f:
                f.write(buf)

    print("== 2. GS8 and RGB888")
    w, h = 40, 30
    g8 = bytearray((x * 7 + y * 3) & 255 for y in range(h) for x in range(w))
    png = pngio.PngEncoder().encode(g8, w, h, format=pngio.GS8)
    back = bytearray(w * h * 2)
    d = pngio.PngDecoder()
    d.open(png)
    d.decode(back)
    for i, v in enumerate(g8):
        want = rgb565(v, v, v)
        assert back[2 * i] | back[2 * i + 1] << 8 == want, (i, v)
    if OUT:
        with open("%s/gs8_40x30.png" % OUT, "wb") as f:
            f.write(png)
    rgb = bytearray((i * 37) & 255 for i in range(w * h * 3))
    png = pngio.PngEncoder(level=6).encode(rgb, w, h, format=pngio.RGB888)
    d.open(png)
    d.decode(back)
    for i in range(w * h):
        want = rgb565(rgb[3 * i], rgb[3 * i + 1], rgb[3 * i + 2])
        assert back[2 * i] | back[2 * i + 1] << 8 == want, i
    print("GS8 decodes to its grey; RGB888 to its RGB565")

    # 13 pixels wide, 3 rows apart in a 21-pixel-wide picture: rows are 3
    # bytes, and the bits past pixel 13 hold junk that must not change the PNG
    w, h, sw = 13, 9, 21
    row = (sw + 7) // 8
    mono = bytearray(row * h)
    for y in range(h):
        for x in range(sw):
            if (x * 3 + y) % 5 < 2 or x >= w:
                mono[y * row + (x >> 3)] |= 0x80 >> (x & 7)
    png = pngio.PngEncoder().encode(mono, w, h, format=pngio.MONO_HLSB, stride=sw)
    clean = bytearray(mono)
    for y in range(h):
        for x in range(w, sw):
            clean[y * row + (x >> 3)] &= ~(0x80 >> (x & 7)) & 255
    assert pngio.PngEncoder().encode(clean, w, h, format=pngio.MONO_HLSB, stride=sw) == png, "junk past the last pixel changed the PNG"
    assert png[24] == 1 and png[25] == 0, "a 1-bit grey PNG"
    back = bytearray(w * h * 2)
    d.open(png)
    d.decode(back)
    for y in range(h):
        for x in range(w):
            on = (mono[y * row + (x >> 3)] >> (7 - (x & 7))) & 1
            v = back[2 * (y * w + x)] | back[2 * (y * w + x) + 1] << 8
            assert v == (0xFFFF if on else 0), (x, y, v)
    if OUT:
        with open("%s/rt_mono_13x9.png" % OUT, "wb") as f:
            f.write(png)
        with open("%s/rt_mono_13x9.raw" % OUT, "wb") as f:
            f.write(back)
    print("MONO_HLSB decodes to its black and white")

    print("== 3. stride, and decode at (x, y)")
    big_w, big_h = 50, 20
    big = picture(big_w, big_h, "grad")
    png = pngio.PngEncoder().encode(big, 30, 10, stride=big_w)     # the top-left 30x10
    target = bytearray(b"\x55" * (60 * 25 * 2))
    d.open(png)
    d.decode(target, 7, 4, stride=60)
    for y in range(25):
        for x in range(60):
            got = target[2 * (y * 60 + x)] | target[2 * (y * 60 + x) + 1] << 8
            if 7 <= x < 37 and 4 <= y < 14:
                src = 2 * ((y - 4) * big_w + (x - 7))
                assert got == big[src] | big[src + 1] << 8, (x, y)
            else:
                assert got == 0x5555, (x, y)
    print("a 30x10 block from a 50-wide stride lands at (7, 4) of a 60x25 target, nothing else touched")
    alpha = bytearray(b"\x5a" * (60 * 25))
    d.open(png)
    d.decode(target, 7, 4, stride=60, alpha=alpha)
    for y in range(25):
        for x in range(60):
            want = 255 if 7 <= x < 37 and 4 <= y < 14 else 0x5A
            assert alpha[y * 60 + x] == want, (x, y, alpha[y * 60 + x])
    d.open(png)
    expect_raises(ValueError, lambda: d.decode(target, 7, 4, stride=60, alpha=bytearray(13 * 60 + 36)), "alpha has")
    d.decode(target, 7, 4, stride=60, alpha=bytearray(13 * 60 + 37))
    print("alpha is 255 over the same block of an opaque PNG, and a short alpha buffer is refused")
    check_clip()
    # Extreme offsets used to enter a row-times-stride calculation that could wrap.
    before, before_alpha = bytes(target), bytes(alpha)
    big_y, big_stride = (1 << 40, 1 << 30) if sys.maxsize > 1 << 32 else (1 << 20, 1 << 12)
    offscreen_errors = (OverflowError,) if NATIVE else (OverflowError, ValueError)
    for x, y, stride in ((0, big_y, big_stride), (1 << 32, 0, 60), (0, 1 << 32, 60)):
        d.open(png)
        try:
            d.decode(target, x, y, stride=stride, alpha=alpha)
        except offscreen_errors:
            pass
        assert target == before and alpha == before_alpha

    for stride in (-1, 0):
        d.open(png)
        expect_raises(ValueError, lambda: d.decode(target, stride=stride), "stride")
    if sys.maxsize <= 0x7fffffff:
        # A nan-boxed 32-bit build accepts this int, but it cannot be a stride.
        d.open(png)
        try:
            d.decode(target, stride=(1 << 31) + 1)
        except (ValueError, OverflowError):
            pass
        else:
            raise AssertionError("stride past half of size_t was accepted")
    print("extreme offsets leave both buffers alone, and invalid strides are refused")

    print("== 4. a UI frame's size, and the time")
    ui = picture(480, 270, "ui")
    for level in (1, 6):
        enc = None
        gc.collect()        # the last encoder's scratch goes before the next one's
        enc = pngio.PngEncoder(level=level)
        if NATIVE:
            before = gc.mem_free()
            enc.encode(ui, 480, 270)
            gc.collect()
            held = before - gc.mem_free()
            print("level %d: the encoder, still referenced, holds %d bytes" % (level, held))
            assert held < 4096, "an encoder keeps its scratch after encode returns"
        t = ticks()
        png = enc.encode(ui, 480, 270)
        ms = ticks() - t
        stored = 270 * (1 + 3 * 480) + 57
        print("level %d: %d bytes, %.2f %% of stored, %d ms to encode" % (level, len(png), 100 * len(png) / stored, ms))
        assert len(png) < stored * 0.02
    d.open(png)
    enc = None          # its scratch goes too, so a board with 2 MB of RAM has room for the frame
    gc.collect()
    back = bytearray(480 * 270 * 2)
    t = ticks()
    d.decode(back)
    print("decode %d ms" % (ticks() - t))
    assert back == ui

    print("== 5. bad arguments and bad data")
    enc = pngio.PngEncoder()
    expect_raises(ValueError, lambda: enc.encode(bytearray(10), 10, 10), "needs")
    expect_raises(ValueError, lambda: enc.encode(bytearray(200), 10, 10, format=9), "format")
    expect_raises(ValueError, lambda: pngio.PngEncoder(level=0), "level")
    expect_raises(ValueError, lambda: d.open(b"GIF89a" + bytes(40)), "not a PNG")
    expected = picture(8, 8, "grad")
    good = pngio.PngEncoder().encode(expected, 8, 8)
    bad = bytearray(good)
    bad[60] ^= 0xFF                 # inside the image data
    d.open(bad)
    expect_raises(ValueError, lambda: d.decode(bytearray(128)), "PNG")
    d.open(bad)
    expect_raises(ValueError, lambda: d.decode(bytearray(0), -8, 0), "PNG")
    d.open(good)
    short_target = bytearray(b"\x55" * 99)
    short_alpha = bytearray(49)
    expect_raises(ValueError, lambda: d.decode(short_target, alpha=bytearray(48)), "alpha has")
    d.decode(short_target, alpha=short_alpha)
    assert short_target[:-1] == expected[:98] and short_target[-1] == 0x55
    assert short_alpha == b"\xff" * 49
    print("short target clips to its complete pixels and clips alpha with it")
    expect_raises(RuntimeError, lambda: pngio.PngDecoder().decode(bytearray(128)), "open()")
    print("each raises, naming the problem")

    print("== 6. open() takes a path and a stream, as well as bytes")
    import os
    path = "pngio_open_test.png"
    with open(path, "wb") as f:
        f.write(good)
    try:
        assert pngio.PngDecoder().open(path) == (8, 8)
        with open(path, "rb") as f:
            assert pngio.PngDecoder().open(f) == (8, 8)
    finally:
        os.remove(path)
    print("a path and a stream each open")
    if NATIVE:
        check_decode_claim(good)
        check_bad_window_header(good)
        for arg in ("x", "y", "stride"):
            check_decode_overflow(good, arg)
        check_decode_memory_retry(good, expected)
        check_window(good)
    print("pngio tests passed, %d ms" % (ticks() - t0))


if __name__ == "__main__":
    main()
