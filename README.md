![Four stripes, red, green, blue and white](assets/stripes.png)

# pngio

pngio is the part of OmniPython that turns an RGB565 framebuffer into a PNG and
back, on MicroPython-compatible boards, CircuitPython-compatible boards and
CPython.

OmniPython firmware has pngio built in. On stock MicroPython 1.29:

```python
import omip
omip.install("pngio")
```

`omip` installs the native `.mpy` that fits your board. Run
`mip.install("github:PyDevices/omnipython/lib/omip.py")` once to put it on the
board. Plain `mip` can't choose a native file. On a desktop,
`pip install omnipython-desktop` gives the same API over Pillow.

See [pngio in the native module catalogue](https://pydevices.github.io/native-modules/#pngio)
for the boards and platforms it has been tested on.

```python
import pngio

# Four 30-pixel stripes: red, green, blue and white in RGB565.
row = b"\x00\xf8" * 30 + b"\xe0\x07" * 30 + b"\x1f\x00" * 30 + b"\xff\xff" * 30
png = pngio.PngEncoder().encode(row * 80, 120, 80)
with open("stripes.png", "wb") as f:
    f.write(png)
print(len(png), "bytes, size %dx%d" % pngio.PngDecoder().open("stripes.png"))
```

```text
665 bytes, size 120x80
```

`stripes.png` is the picture at the top of this page. Pillow's compressor on a
desktop gives a different number of bytes for the same picture.

[API](#api) · [Examples](examples/) · [Roadmap](ROADMAP.md)

It compresses for real: a 480x270 screen of flat panels encodes to under 5 KB,
not the 389 KB of an uncompressed one, in a few milliseconds on a desktop.
[`examples/pngio_simpletest.py`](examples/pngio_simpletest.py) saves a picture
as a PNG, loads it back, and checks every pixel.

## API

### `pngio.PngEncoder(level=1)`

`level` is 1 (fastest) to 9 (smallest). An encoder holds no memory between
calls: each `encode` takes its scratch (about 0.85 MB for a 480x270 frame) and
gives it back before it returns.

### `encode(buffer, width, height, *, format=pngio.RGB565, stride=None, swap=False) -> bytes`

`format` is `RGB565` (native-order 16-bit, what displaydev framebuffers hold),
`GS8` (a byte of grey), `RGB888` (R, G, B bytes) or `MONO_HLSB` (a bit a pixel,
the leftmost in the top bit, each row starting on a new byte, written as a
one-bit grey PNG). `stride` is the distance between rows in pixels, for
encoding a block of a bigger picture. `swap=True`
reads RGB565 as big-endian. RGB565 becomes 8-bit RGB by bit replication, so
31 is 255.

### `pngio.PngDecoder()`

### `open(source) -> (width, height)`

`source` is bytes-like, a path or a binary stream. `width` and `height` are
properties too, after a successful `open()`.

### `decode(target, x=0, y=0, *, stride=None, alpha=None)`

Native-order RGB565 into a writable buffer, with the image's top-left at
`(x, y)` and rows `stride` pixels apart (default: the image's width). It reads
8-bit grey, RGB, palette, grey with alpha and RGBA, and 1, 2 and 4-bit grey and
palette. It refuses interlaced PNGs and 16-bit depth. One decode per `open()`.
A decoder handles one decode at a time, so give each thread its own instance.

The decoder can draw into a band. Pass the band's width as `stride` and
place the image relative to the band's top-left. You can use negative
coordinates. The decoder writes only pixels inside the target, including any
complete pixels in a partial last row.

The colour goes into the target as it is, not blended. For the transparency,
pass `alpha`, a writable buffer of one byte a pixel with the same `x`, `y` and
`stride` as the target:

```python
w, h = d.open("sprite.png")
pix, alpha = bytearray(w * h * 2), bytearray(w * h)
d.decode(pix, alpha=alpha)                          # 0 transparent, 255 opaque
```

The same pass also writes each pixel's opacity: the alpha channel for grey with
alpha and RGBA, the `tRNS` table for palette, grey and RGB files that have one,
and 255 for an opaque PNG. The same clipping applies to both buffers. Size
`alpha` to cover the last pixel written using the target's stride.

For repeated draws, create a `PngDecoder(reuse_window=True)` and use that
instance for each `open()` and `decode()` pair. In firmware and the native
module, the first decode allocates a 32 KiB inflate window that stays with the
decoder until it is collected. By default, each decode allocates and frees its
own window.

Bad arguments and bad data raise `ValueError`, saying what's wrong. A corrupt
image is caught by its checksum. On a firmware without the `deflate` module,
`decode()` raises `OSError`, because that's the inflater it uses.

## LVGL image decoder

When a MicroPython firmware builds `pngio` and `lvgl` together, `pngio` becomes
LVGL's PNG decoder and LVGL's own LodePNG copy is compiled out
(`LV_USE_LODEPNG=0` across the whole build). `lv.init()` registers `"pngio"`
automatically — no `import pngio` is needed, including after an
`lv.deinit()` / `lv.init()` cycle — so `lv.image` draws PNGs from memory
(`lv.image_dsc_t`) and from files (through a registered LVGL filesystem driver
such as `fs_driver.py`) with one PNG decoder in the firmware:

```python
import lvgl as lv
lv.init()                           # registers pngio's LVGL decoder automatically

img = lv.image(lv.screen_active())
img.set_src("S:icon.png")           # or an lv.image_dsc_t over PNG bytes in memory
```

Unlike `PngDecoder.decode()`, which writes straight into your buffers, the
LVGL decoder hands LVGL one image with its transparency in it: images with alpha (grey+alpha, RGBA, or a
`tRNS` chunk on palette, greyscale or RGB) decode to `LV_COLOR_FORMAT_ARGB8888`,
while opaque PNGs decode to `LV_COLOR_FORMAT_RGB888`. Adam7 interlaced PNGs are
supported through LVGL as well; 16-bit per channel PNGs are refused (matching
LVGL 9.6's LodePNG wrapper). Whole images are decoded at `open` into LVGL's
image-cache allocator using `lv_malloc` and MicroPython's `uzlib`, so no Python
exception unwinds through LVGL's C draw path.

Two diagnostic helpers exist on every build (for the same CMake QSTR reason as
`jpegio`):

- `pngio.register_lvgl_decoder() -> bool` — `True` when this call added the
  decoder, `False` when it was already registered, or `RuntimeError` when LVGL
  is not initialised or was not in the build (`PNGIO_LVGL=0`/`1` in Make or
  `-DPNGIO_LVGL=OFF`/`ON` in CMake overrides sibling detection).
- `pngio.lvgl_decoders() -> tuple` — LVGL's registered decoder names in lookup
  order (`("pngio", "BIN")` after `lv.init()`), or `()` when LVGL is not
  initialised or was not in the build.

LVGL built without `pngio` keeps LodePNG, and CPython and CircuitPython builds
are unchanged.

## How

Each row takes the PNG filter (None, Sub, Up or Paeth) whose output has the
smallest sum, which turns a flat screen into runs of zeros. The image is then
one deflate stream with fixed Huffman codes. Matches come from a hash of the
next three bytes, with a chain of earlier positions that the level makes
deeper. Decoding inflates one scanline at a time through MicroPython's own
uzlib, so it holds two rows and a 32 KB window rather than the whole image.

## A native .mpy for stock MicroPython

[`natmod/`](natmod) builds `pngio.mpy` from this repository's C, with its own
copy of MicroPython's uzlib inflate, so `decode()` works whether the firmware
has `deflate` or not. It uses the
[native module build kit](https://github.com/PyDevices/micropython-natmod),
which the first build clones into `natmod/` (set `NATMOD_DIR` to use your own
checkout). Point `MPY_DIR` at a checkout of the MicroPython release the board
runs, with `mpy-cross` built, since a native file's format is tied to it:

```bash
git clone --branch v1.29.0 https://github.com/micropython/micropython
make -C micropython/mpy-cross
make -C natmod MPY_DIR="$PWD/micropython" ARCH=xtensawin
```

Copy `natmod/pngio.mpy` onto the board as `/lib/pngio.mpy`.

| `ARCH` | Chips | Size |
|---|---|---|
| `xtensawin` | ESP32, ESP32-S3 | 11.9 KB |
| `rv32imc` | ESP32-C3, ESP32-C6, ESP32-P4 | 13.5 KB |
| `armv6m` | RP2040 | 12.1 KB |
| `armv7emsp` | RP2350, STM32 | 11.1 KB |
| `x64` | the unix port on a PC | 14.8 KB |

The released `xtensawin` file uses zero-overhead loop instructions that the
ESP32-S2 lacks.

The build needs pyelftools and `ar` in the Python that Make runs, and that
architecture's GCC on `PATH`: Espressif's `xtensa-esp-elf` for `xtensawin`,
`riscv64-unknown-elf-gcc` with picolibc for `rv32imc`, and `arm-none-eabi-gcc`
with newlib for `armv6m` and `armv7emsp`.

On MicroPython a package folder, or a `.py`, wins over a `.mpy` of the same
name in the same folder, so remove any other `pngio` from that folder.

## Build it into firmware

pngio is a MicroPython user C module, and this repository is its folder. Clone
it, then name it in `USER_C_MODULES`:

```bash
make -C micropython/ports/unix submodules
make -C micropython/ports/unix USER_C_MODULES="$PWD/pngio"
```

The ports that build with CMake, such as `rp2` and `esp32`, take the same
setting:

```bash
make -C micropython/ports/rp2 submodules
make -C micropython/ports/rp2 USER_C_MODULES="$PWD/pngio"
```

To have pngio be LVGL's PNG decoder, name the `ports/micropython` folder of
[omnipython-lvgl](https://github.com/PyDevices/omnipython-lvgl) in
`USER_C_MODULES` as well.

## Tests

[`tests/test_pngio.py`](tests/test_pngio.py) runs on any MicroPython and on CPython: exact round
trips, the formats, a stride and a placed decode, a UI frame's size, and the
errors. [`tests/check_pngio_pillow.py`](tests/check_pngio_pillow.py) checks both ways on the PC. Pillow
reads every file pngio wrote, and pngio reads Pillow's files in every layout
it supports, with Pillow's own filters and dynamic Huffman blocks.
[`tests/test_pngio_lvgl.py`](tests/test_pngio_lvgl.py) checks LVGL registration after `lv.init()` alone,
pixel rendering across RGB, RGBA, greyscale, greyscale+alpha, palette, `tRNS`
and Adam7 PNGs from memory and files, corrupt-file handling, and `lv.deinit()` /
`lv.init()` cycles. It prints `SKIP` on a build without LVGL.

```bash
micropython -X heapsize=32M tests/test_pngio.py --out /tmp/png
python tests/check_pngio_pillow.py micropython /tmp/png
micropython tests/test_pngio_lvgl.py
```

OmniPython is made by [PyDevices](https://pydevices.com).
