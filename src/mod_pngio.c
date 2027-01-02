// pngio for MicroPython: PNG encode and decode, beside jpegio.
//
//   png = pngio.PngEncoder(level=1).encode(fb, 480, 270)        # bytes
//   d = pngio.PngDecoder(); w, h = d.open(png); d.decode(buf)   # RGB565 into buf
//
// The engine is pngio_core.c. Decoding inflates through MicroPython's own
// uzlib (the `deflate` module's), one scanline at a time. On CPython,
// omnipython-desktop's pngio.py gives the same API over Pillow.
//
// SPDX-License-Identifier: MIT

#include <string.h>

#include "py/builtin.h"
#include "py/obj.h"
#include "py/runtime.h"
#include "py/stream.h"
#include "py/objstr.h"

#include "pngio_core.h"

#ifndef PNGIO_LVGL_DECODER
#define PNGIO_LVGL_DECODER 0
#endif
#if PNGIO_LVGL_DECODER
#include "lvgl_decoder.h"
#endif

#if MICROPY_PY_DEFLATE
#include "lib/uzlib/uzlib.h"
#ifdef TINF_DATA_ERROR
// CircuitPython carries the older uzlib: the decompressor is TINF_DATA, the
// source callback takes it and the owner is in `self`, the status is TINF_*,
// and the zlib header has a call of its own. Same inflate underneath.
#define PNGIO_OLD_UZLIB 1
typedef TINF_DATA uzlib_uncomp_t;
#define UZLIB_DONE TINF_DONE
#else
#define PNGIO_OLD_UZLIB 0
#endif
#endif

// Argument tables for mp_arg_parse_all. Constant in a firmware build; a native
// .mpy builds them on the stack, because its qstrs aren't constants.
#if MICROPY_ENABLE_DYNRUNTIME
#define PNGIO_ARG_TABLE const
#else
#define PNGIO_ARG_TABLE static const
#endif

// --- PngEncoder ----------------------------------------------------------------

typedef struct {
    mp_obj_base_t base;
    int level;
} pngio_encoder_obj_t;

static mp_obj_t pngio_encoder_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *all_args) {
    enum { ARG_level };
    PNGIO_ARG_TABLE mp_arg_t allowed[] = {
        { MP_QSTR_level, MP_ARG_INT, { .u_int = 1 } },
    };
    mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
    mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed), allowed, a);
    if (a[ARG_level].u_int < 1 || a[ARG_level].u_int > 9) {
        mp_raise_ValueError(MP_ERROR_TEXT("level must be 1..9"));
    }
    pngio_encoder_obj_t *self = mp_obj_malloc(pngio_encoder_obj_t, type);
    self->level = a[ARG_level].u_int;
    return MP_OBJ_FROM_PTR(self);
}

// encode(buffer, width, height, *, format=RGB565, stride=None, swap=False) -> bytes
static mp_obj_t pngio_encoder_encode(size_t n_args, const mp_obj_t *pos, mp_map_t *kw) {
    enum { ARG_self, ARG_buffer, ARG_width, ARG_height, ARG_format, ARG_stride, ARG_swap };
    PNGIO_ARG_TABLE mp_arg_t allowed[] = {
        { MP_QSTR_self, MP_ARG_REQUIRED | MP_ARG_OBJ, { .u_obj = MP_OBJ_NULL } },
        { MP_QSTR_buffer, MP_ARG_REQUIRED | MP_ARG_OBJ, { .u_obj = MP_OBJ_NULL } },
        { MP_QSTR_width, MP_ARG_REQUIRED | MP_ARG_INT, { .u_int = 0 } },
        { MP_QSTR_height, MP_ARG_REQUIRED | MP_ARG_INT, { .u_int = 0 } },
        { MP_QSTR_format, MP_ARG_KW_ONLY | MP_ARG_INT, { .u_int = PNGIO_RGB565 } },
        { MP_QSTR_stride, MP_ARG_KW_ONLY | MP_ARG_OBJ, { .u_rom_obj = MP_ROM_NONE } },
        { MP_QSTR_swap, MP_ARG_KW_ONLY | MP_ARG_BOOL, { .u_bool = false } },
    };
    mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
    mp_arg_parse_all(n_args, pos, kw, MP_ARRAY_SIZE(allowed), allowed, a);
    pngio_encoder_obj_t *self = MP_OBJ_TO_PTR(a[ARG_self].u_obj);
    mp_int_t w = a[ARG_width].u_int, h = a[ARG_height].u_int;
    int fmt = a[ARG_format].u_int;
    if (w < 1 || h < 1 || w > 32767 || h > 32767) {
        mp_raise_ValueError(MP_ERROR_TEXT("width and height must be 1..32767"));
    }
    if (fmt != PNGIO_RGB565 && fmt != PNGIO_GS8 && fmt != PNGIO_RGB888 && fmt != PNGIO_MONO_HLSB) {
        mp_raise_ValueError(MP_ERROR_TEXT("format must be RGB565, GS8, RGB888 or MONO_HLSB"));
    }
    mp_int_t stride = a[ARG_stride].u_obj == mp_const_none ? w : mp_obj_get_int(a[ARG_stride].u_obj);
    if (stride < w) {
        mp_raise_ValueError(MP_ERROR_TEXT("stride must be at least width"));
    }
    mp_buffer_info_t src;
    mp_get_buffer_raise(a[ARG_buffer].u_obj, &src, MP_BUFFER_READ);
    const size_t need = pngio_src_need(w, h, stride, fmt);
    if (src.len < need) {
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("buffer has %d bytes; %dx%d needs %d"),
            (int)src.len, (int)w, (int)h, (int)need);
    }
    // The scratch (the deflate window and hash tables, about 0.8 MB for a
    // 480x270 frame) lives only for this call, so an encoder that stays
    // referenced holds nothing. A raise below leaves it to the collector.
    const size_t work_len = pngio_encode_work(w, h, fmt, self->level), cap = pngio_encode_bound(w, h, fmt);
    uint8_t *work = m_new(uint8_t, work_len);
    uint8_t *out = m_new(uint8_t, cap);
    size_t len = 0;
    MP_THREAD_GIL_EXIT();
    const char *why = pngio_encode(src.buf, w, h, stride, fmt, a[ARG_swap].u_bool, self->level,
        work, out, cap, &len);
    MP_THREAD_GIL_ENTER();
    m_del(uint8_t, work, work_len);
    if (why != NULL) {
        m_del(uint8_t, out, cap);
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("pngio: %s"), why);
    }
    mp_obj_t result = mp_obj_new_bytes(out, len);
    m_del(uint8_t, out, cap);
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(pngio_encoder_encode_obj, 4, pngio_encoder_encode);

#if !MICROPY_ENABLE_DYNRUNTIME
static const mp_rom_map_elem_t pngio_encoder_locals_table[] = {
    { MP_ROM_QSTR(MP_QSTR_encode), MP_ROM_PTR(&pngio_encoder_encode_obj) },
};
static MP_DEFINE_CONST_DICT(pngio_encoder_locals, pngio_encoder_locals_table);

MP_DEFINE_CONST_OBJ_TYPE(
    pngio_encoder_type,
    MP_QSTR_PngEncoder,
    MP_TYPE_FLAG_NONE,
    make_new, pngio_encoder_make_new,
    locals_dict, &pngio_encoder_locals
    );
#endif

// --- PngDecoder ----------------------------------------------------------------

typedef struct {
    mp_obj_base_t base;
    mp_obj_t source;        // pending PNG, or MP_OBJ_SENTINEL during decode setup
    pngio_info_t info;
    uint8_t *window;
    bool reuse_window;
} pngio_decoder_obj_t;

static mp_obj_t pngio_decoder_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *all_args) {
    enum { ARG_reuse_window };
    PNGIO_ARG_TABLE mp_arg_t allowed[] = {
        { MP_QSTR_reuse_window, MP_ARG_KW_ONLY | MP_ARG_BOOL, { .u_bool = false } },
    };
    mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
    mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed), allowed, a);
    pngio_decoder_obj_t *self = mp_obj_malloc(pngio_decoder_obj_t, type);
    self->source = MP_OBJ_NULL;
    self->window = NULL;
    self->reuse_window = a[ARG_reuse_window].u_bool;
    return MP_OBJ_FROM_PTR(self);
}

// The whole file as bytes, from a path or a stream.
static mp_obj_t pngio_read_all(mp_obj_t src) {
    mp_obj_t f = src;
    bool close = false;
    if (mp_obj_is_str(src)) {
        mp_obj_t args[2] = { src, MP_OBJ_NEW_QSTR(MP_QSTR_rb) };
        f = mp_builtin_open(2, args, (mp_map_t *)&mp_const_empty_map);
        close = true;
    }
    mp_obj_t data = mp_call_function_0(mp_load_attr(f, MP_QSTR_read));
    if (close) {
        mp_stream_close(f);
    }
    return data;
}

// open(source) -> (width, height): bytes-like, a path, or a binary stream
static mp_obj_t pngio_decoder_open(mp_obj_t self_in, mp_obj_t source) {
    pngio_decoder_obj_t *self = MP_OBJ_TO_PTR(self_in);
    self->source = MP_OBJ_NULL;
    mp_buffer_info_t b;
    // A str has the buffer protocol too, so test for a path first.
    if (mp_obj_is_str(source) || !mp_get_buffer(source, &b, MP_BUFFER_READ)) {
        source = pngio_read_all(source);
        mp_get_buffer_raise(source, &b, MP_BUFFER_READ);
    }
    const char *why = pngio_parse(b.buf, b.len, &self->info);
    if (why != NULL) {
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("pngio: %s"), why);
    }
    self->source = source;
    mp_obj_t wh[2] = { MP_OBJ_NEW_SMALL_INT(self->info.width), MP_OBJ_NEW_SMALL_INT(self->info.height) };
    return mp_obj_new_tuple(2, wh);
}
static MP_DEFINE_CONST_FUN_OBJ_2(pngio_decoder_open_obj, pngio_decoder_open);

#if MICROPY_PY_DEFLATE
#define PNGIO_WINDOW_SIZE 32768

// The decompressor and where it is in the PNG's chunks, together: uzlib hands
// its source callback only source_read_data, and the callback has to move
// the decompressor's source on to the next IDAT.
typedef struct {
    uzlib_uncomp_t d;
    const uint8_t *png;
    size_t len, pos;
} pngio_inflate_t;

#if PNGIO_OLD_UZLIB
static int pngio_next_byte(uzlib_uncomp_t *d) {
    pngio_inflate_t *z = d->self;
#else
static int pngio_next_byte(void *data) {
    pngio_inflate_t *z = data;
#endif
    const uint8_t *p;
    size_t n;
    while (pngio_next_idat(z->png, z->len, &z->pos, &p, &n)) {
        if (n) {
            z->d.source = p + 1;
            z->d.source_limit = p + n;
            return p[0];
        }
    }
    return -1;
}

// Inflate exactly n bytes into dst; NULL, or why not.
static const char *pngio_inflate(pngio_inflate_t *z, uint8_t *dst, size_t n) {
    z->d.dest = dst;
    z->d.dest_limit = dst + n;
    while (z->d.dest < z->d.dest_limit) {
        int st = uzlib_uncompress_chksum(&z->d);
        if (st == UZLIB_DONE) {
            break;
        }
        if (st < 0) {
            return "PNG image data is corrupt";
        }
    }
    return z->d.dest == z->d.dest_limit ? NULL : "PNG image data ends early";
}

// After the last row: read on to the end of the stream, so uzlib checks its
// Adler-32 (a corrupt image can inflate to the right number of bytes).
static const char *pngio_inflate_finish(pngio_inflate_t *z) {
    uint8_t tail[16];
    for (int i = 0; i < 64; i++) {
        z->d.dest = tail;
        z->d.dest_limit = tail + sizeof(tail);
        int st = uzlib_uncompress_chksum(&z->d);
        if (st == UZLIB_DONE) {
            return NULL;
        }
        if (st < 0) {
            return "PNG image data is corrupt";
        }
    }
    return "PNG image data runs on past the image";
}

static mp_int_t pngio_decode_int(mp_obj_t obj) {
    #if MICROPY_ENABLE_DYNRUNTIME
    // The native ABI's direct integer conversion truncates. MP_ARG_INT
    // uses the interpreter's checked conversion, including __int__.
    const mp_arg_t arg = { .flags = MP_ARG_INT };
    mp_arg_val_t value;
    mp_arg_parse_all(1, &obj, (mp_map_t *)&mp_const_empty_map, 1, &arg, &value);
    return value.u_int;
    #else
    return mp_obj_get_int(obj);
    #endif
}

// Intersect one image axis with the target before narrowing the offset or
// negating it. On some ports mp_int_t is wider than size_t.
static uint32_t pngio_clip_axis(mp_int_t offset, uint32_t length, size_t limit, uint32_t *src, size_t *dst) {
    *src = 0;
    *dst = 0;
    if (offset < 0) {
        if (offset <= -(mp_int_t)length) {
            return 0;
        }
        *src = (uint32_t)-offset;
    } else {
        if ((unsigned long long)offset >= limit) {
            return 0;
        }
        *dst = (size_t)offset;
    }
    const size_t available = limit - *dst;
    const uint32_t remaining = length - *src;
    return available < remaining ? (uint32_t)available : remaining;
}
#endif

// decode(target, x=0, y=0, *, stride=None, alpha=None): native-order RGB565
// into target, and the opacity into alpha
static mp_obj_t pngio_decoder_decode(size_t n_args, const mp_obj_t *pos, mp_map_t *kw) {
    enum { ARG_self, ARG_target, ARG_x, ARG_y, ARG_stride, ARG_alpha };
    PNGIO_ARG_TABLE mp_arg_t allowed[] = {
        { MP_QSTR_self, MP_ARG_REQUIRED | MP_ARG_OBJ, { .u_obj = MP_OBJ_NULL } },
        { MP_QSTR_target, MP_ARG_REQUIRED | MP_ARG_OBJ, { .u_obj = MP_OBJ_NULL } },
        { MP_QSTR_x, MP_ARG_OBJ, { .u_rom_obj = MP_ROM_INT(0) } },
        { MP_QSTR_y, MP_ARG_OBJ, { .u_rom_obj = MP_ROM_INT(0) } },
        { MP_QSTR_stride, MP_ARG_KW_ONLY | MP_ARG_OBJ, { .u_rom_obj = MP_ROM_NONE } },
        { MP_QSTR_alpha, MP_ARG_KW_ONLY | MP_ARG_OBJ, { .u_rom_obj = MP_ROM_NONE } },
    };
    mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
    mp_arg_parse_all(n_args, pos, kw, MP_ARRAY_SIZE(allowed), allowed, a);
    pngio_decoder_obj_t *self = MP_OBJ_TO_PTR(a[ARG_self].u_obj);
    // Keep the claimed buffer alive while the inflater holds pointers into it.
    volatile mp_obj_t source = self->source;
    if (source == MP_OBJ_NULL || source == MP_OBJ_SENTINEL) {
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("decode() without open()"));
        return mp_const_none;
    }
    #if !MICROPY_PY_DEFLATE
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("pngio: decoding needs the deflate module in this firmware"));
    #else
    const pngio_info_t snapshot = self->info;
    const pngio_info_t *info = &snapshot;
    const size_t line = 1 + info->rowbytes;
    self->source = MP_OBJ_SENTINEL;
    // Keep the claim through validation and allocation so either can be retried.
    pngio_inflate_t *volatile inflater = NULL;
    uint8_t *volatile scanlines = NULL;
    nlr_buf_t nlr;
    if (nlr_push(&nlr) != 0) {
        if (scanlines != NULL) {
            m_del(uint8_t, scanlines, 2 * line);
        }
        if (inflater != NULL) {
            m_del_obj(pngio_inflate_t, inflater);
        }
        if (self->source == MP_OBJ_SENTINEL) {
            self->source = source;
        }
        nlr_raise(MP_OBJ_FROM_PTR(nlr.ret_val));
    }
    const mp_int_t x = pngio_decode_int(a[ARG_x].u_obj), y = pngio_decode_int(a[ARG_y].u_obj);
    const mp_int_t stride_arg = a[ARG_stride].u_obj == mp_const_none ? (mp_int_t)info->width : pngio_decode_int(a[ARG_stride].u_obj);
    if (stride_arg < 1 || (unsigned long long)stride_arg > SIZE_MAX / 2) {
        mp_raise_ValueError(MP_ERROR_TEXT("stride is out of range"));
    }
    const size_t stride = (size_t)stride_arg;
    mp_buffer_info_t dst;
    mp_get_buffer_raise(a[ARG_target].u_obj, &dst, MP_BUFFER_WRITE);
    const size_t capacity = dst.len / 2;
    uint32_t src_x, src_y;
    size_t dst_x, dst_y;
    const uint32_t width = pngio_clip_axis(x, info->width, stride, &src_x, &dst_x);
    // Count rows that reach dst_x, including a short final row when it has pixels there.
    const size_t target_rows = width && capacity > dst_x ? 1 + (capacity - 1 - dst_x) / stride : 0;
    const uint32_t height = pngio_clip_axis(y, info->height, target_rows, &src_y, &dst_y);
    size_t pixels = 0;
    uint32_t last_width = 0;
    if (height) {
        const size_t last = (dst_y + height - 1) * stride + dst_x;
        last_width = capacity - last < width ? (uint32_t)(capacity - last) : width;
        pixels = last + last_width;
    }
    uint8_t *alpha = NULL;
    if (a[ARG_alpha].u_obj != mp_const_none) {
        mp_buffer_info_t abuf;
        mp_get_buffer_raise(a[ARG_alpha].u_obj, &abuf, MP_BUFFER_WRITE);
        if (abuf.len < pixels) {
            mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("alpha has %d bytes; %dx%d at (%d, %d) with stride %d needs %d"),
                (int)abuf.len, (int)info->width, (int)info->height, (int)x, (int)y, (int)stride, (int)(pixels));
        }
        alpha = abuf.buf;
    }
    mp_buffer_info_t src;
    mp_get_buffer_raise(source, &src, MP_BUFFER_READ);

    pngio_inflate_t *z = m_new_obj(pngio_inflate_t);
    inflater = z;
    memset(z, 0, sizeof(*z));
    z->png = src.buf;
    z->len = src.len;
    #if PNGIO_OLD_UZLIB
    z->d.self = z;
    #else
    z->d.source_read_data = z;
    #endif
    z->d.source_read_cb = pngio_next_byte;
    const char *why = NULL;
    #if PNGIO_OLD_UZLIB
    if (uzlib_zlib_parse_header(&z->d) < 0) {
        why = "PNG image data has no zlib header";
    }
    #else
    int wbits;
    if (uzlib_parse_zlib_gzip_header(&z->d, &wbits) != UZLIB_HEADER_ZLIB) {
        why = "PNG image data has no zlib header";
    }
    #endif
    uint8_t *rows = NULL, *window = NULL;
    if (why == NULL) {
        rows = m_new(uint8_t, 2 * line);
        scanlines = rows;
        window = self->window;
        self->window = NULL;
        if (window == NULL) {
            window = m_new(uint8_t, PNGIO_WINDOW_SIZE);
        }
    }
    nlr_pop();
    if (self->source == MP_OBJ_SENTINEL) {
        self->source = MP_OBJ_NULL;
    }
    if (why == NULL) {
        uint8_t *cur = rows, *prev = rows + line;
        memset(prev, 0, line);
        // A malformed stream can reference unwritten history in uzlib.
        memset(window, 0, PNGIO_WINDOW_SIZE);
        uzlib_uncompress_init(&z->d, window, PNGIO_WINDOW_SIZE);
        uint16_t *out = (uint16_t *)dst.buf;
        for (uint32_t r = 0; r < info->height && why == NULL; r++) {
            why = pngio_inflate(z, cur, line);
            if (why == NULL) {
                why = pngio_unfilter(cur[0], cur + 1, prev + 1, info->rowbytes, info->bpp);
            }
            if (why == NULL) {
                // All rows feed the PNG filters and checksum, even outside the target.
                if (r >= src_y && r < src_y + height) {
                    const size_t at = (dst_y + (r - src_y)) * stride + dst_x;
                    const uint32_t count = r + 1 == src_y + height ? last_width : width;
                    pngio_row_to_565(info, cur + 1, out + at, src_x, count);
                    if (alpha != NULL) {
                        pngio_row_to_alpha(info, cur + 1, alpha + at, src_x, count);
                    }
                }
                uint8_t *t = prev;
                prev = cur;
                cur = t;
            }
        }
        if (why == NULL) {
            why = pngio_inflate_finish(z);
        }
        m_del(uint8_t, rows, 2 * line);
        if (self->reuse_window && self->window == NULL) {
            self->window = window;
        } else {
            m_del(uint8_t, window, PNGIO_WINDOW_SIZE);
        }
    }
    (void)source;
    m_del_obj(pngio_inflate_t, z);
    if (why != NULL) {
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("pngio: %s"), why);
    }
    return mp_const_none;
    #endif
}
static MP_DEFINE_CONST_FUN_OBJ_KW(pngio_decoder_decode_obj, 2, pngio_decoder_decode);

static mp_obj_t pngio_decoder_attr_size(mp_obj_t self_in, int which) {
    pngio_decoder_obj_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->info.width == 0) {
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("width needs a successful open()"));
    }
    return MP_OBJ_NEW_SMALL_INT(which ? self->info.height : self->info.width);
}

static void pngio_decoder_attr(mp_obj_t self_in, qstr attr, mp_obj_t *dest) {
    if (dest[0] != MP_OBJ_NULL) {
        return;                         // width and height can't be set
    }
    if (attr == MP_QSTR_width || attr == MP_QSTR_height) {
        dest[0] = pngio_decoder_attr_size(self_in, attr == MP_QSTR_height);
    } else {
        dest[1] = MP_OBJ_SENTINEL;      // the methods
    }
}

#if !MICROPY_ENABLE_DYNRUNTIME
static const mp_rom_map_elem_t pngio_decoder_locals_table[] = {
    { MP_ROM_QSTR(MP_QSTR_open), MP_ROM_PTR(&pngio_decoder_open_obj) },
    { MP_ROM_QSTR(MP_QSTR_decode), MP_ROM_PTR(&pngio_decoder_decode_obj) },
};
static MP_DEFINE_CONST_DICT(pngio_decoder_locals, pngio_decoder_locals_table);

MP_DEFINE_CONST_OBJ_TYPE(
    pngio_decoder_type,
    MP_QSTR_PngDecoder,
    MP_TYPE_FLAG_NONE,
    make_new, pngio_decoder_make_new,
    attr, pngio_decoder_attr,
    locals_dict, &pngio_decoder_locals
    );
#endif

// --- LVGL image decoder ------------------------------------------------------
//
// register_lvgl_decoder() and lvgl_decoders() are module attributes on EVERY
// build; only the decoder itself (lvgl_decoder.c) is conditional. See jpegio's
// README.md: the API stays uniform, and CMake ports collect QSTRs without
// usermod INTERFACE defines.

static mp_obj_t pngio_register_lvgl_decoder(void) {
    #if PNGIO_LVGL_DECODER
    if (pngio_lvgl_decoder_registered()) {
        return mp_const_false;
    }
    if (!pngio_lvgl_decoder_register()) {
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("register_lvgl_decoder() needs an initialised LVGL: lv.init() first"));
    }
    return mp_const_true;
    #else
    mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("pngio was built without its LVGL decoder: lvgl was not in the build (name both modules, or rebuild with PNGIO_LVGL=1)"));
    return mp_const_none;   // a native module's raise isn't marked noreturn
    #endif
}
static MP_DEFINE_CONST_FUN_OBJ_0(pngio_register_lvgl_decoder_obj, pngio_register_lvgl_decoder);

static mp_obj_t pngio_lvgl_decoders(void) {
    #if PNGIO_LVGL_DECODER
    size_t n = 0;
    while (pngio_lvgl_decoder_name_at(n) != NULL) {
        n++;
    }
    mp_obj_tuple_t *names = MP_OBJ_TO_PTR(mp_obj_new_tuple(n, NULL));
    for (size_t i = 0; i < n; i++) {
        const char *name = pngio_lvgl_decoder_name_at(i);
        names->items[i] = mp_obj_new_str(name, strlen(name));
    }
    return MP_OBJ_FROM_PTR(names);
    #else
    return mp_obj_new_tuple(0, NULL);
    #endif
}
static MP_DEFINE_CONST_FUN_OBJ_0(pngio_lvgl_decoders_obj, pngio_lvgl_decoders);

#if PNGIO_LVGL_DECODER
static mp_obj_t pngio___init__(void) {
    pngio_lvgl_decoder_register();      // no-op (false) until lv.init() has run
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(pngio___init___obj, pngio___init__);
#endif

// pngio.__revision__: which pngio this firmware was built from. The build
// passes PNGIO_REVISION (git describe) as a compile definition; a build with no
// git says "unknown" rather than guessing.
#ifndef PNGIO_REVISION
#define PNGIO_REVISION "unknown"
#endif
#if !MICROPY_ENABLE_DYNRUNTIME
static const MP_DEFINE_STR_OBJ(pngio_revision_obj, PNGIO_REVISION);

static const mp_rom_map_elem_t pngio_module_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_pngio) },
    { MP_ROM_QSTR(MP_QSTR___revision__), MP_ROM_PTR(&pngio_revision_obj) },
    { MP_ROM_QSTR(MP_QSTR_PngEncoder), MP_ROM_PTR(&pngio_encoder_type) },
    { MP_ROM_QSTR(MP_QSTR_PngDecoder), MP_ROM_PTR(&pngio_decoder_type) },
    { MP_ROM_QSTR(MP_QSTR_RGB565), MP_ROM_INT(PNGIO_RGB565) },
    { MP_ROM_QSTR(MP_QSTR_GS8), MP_ROM_INT(PNGIO_GS8) },
    { MP_ROM_QSTR(MP_QSTR_RGB888), MP_ROM_INT(PNGIO_RGB888) },
    { MP_ROM_QSTR(MP_QSTR_MONO_HLSB), MP_ROM_INT(PNGIO_MONO_HLSB) },
    #if PNGIO_LVGL_DECODER
    { MP_ROM_QSTR(MP_QSTR___init__), MP_ROM_PTR(&pngio___init___obj) },
    #endif
    { MP_ROM_QSTR(MP_QSTR_register_lvgl_decoder), MP_ROM_PTR(&pngio_register_lvgl_decoder_obj) },
    { MP_ROM_QSTR(MP_QSTR_lvgl_decoders), MP_ROM_PTR(&pngio_lvgl_decoders_obj) },
};
static MP_DEFINE_CONST_DICT(pngio_module_globals, pngio_module_globals_table);

const mp_obj_module_t pngio_user_cmodule = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *)&pngio_module_globals,
};

MP_REGISTER_MODULE(MP_QSTR_pngio, pngio_user_cmodule);
#endif
