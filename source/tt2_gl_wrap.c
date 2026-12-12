/* tt2_gl_wrap.c -- OpenGL ES 3.2 driver-workaround wrappers for Mesa 20.1
 * Nouveau (NV120) via gl_mesa.c's weak port_gl_wrap() hook.
 *
 * Fixes corrupted/block-sliced TextMeshPro / DynamicFont glyphs (e.g.
 * FigureNameTextMP on shop boxes) caused by:
 *   1. Mesa 20.1 nvc0 8-bit/16-bit texture tiling & sub-image bugs on
 *      1-/2-channel formats (GL_ALPHA, GL_LUMINANCE, GL_LUMINANCE_ALPHA, GL_R8):
 *      promotes those 2D textures to RGBA8 / GL_RGBA and expands CPU-side
 *      (including PBOs) on glTexStorage2D / glTexImage2D / glTexSubImage2D.
 *   2. Non-zero GL_UNPACK_ROW_LENGTH / SKIP_PIXELS / SKIP_ROWS or non-1 unpack
 *      alignment on Mesa 20.1 nvc0: repacks client uploads to a contiguous
 *      tightly packed buffer and withholds GL_EXT_unpack_subimage.
 *   3. Corrupt cached shader binaries via GL_OES_get_program_binary: withholds
 *      the extension and reports GL_NUM_PROGRAM_BINARY_FORMATS = 0.
 * MIT. */
#include "rt_settings.h"

#if DCR_GL_MESA
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES3/gl3.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#include "dcr_config.h"
#include "gl_layer.h"
#include "su_video.h"
#include "util.h"

/* Standard GL constants (defined explicitly so GLES headers never diverge). */
#define TT2_GL_UNPACK_ROW_LENGTH          0x0CF2u
#define TT2_GL_UNPACK_SKIP_ROWS           0x0CF3u
#define TT2_GL_UNPACK_SKIP_PIXELS         0x0CF4u
#define TT2_GL_UNPACK_ALIGNMENT           0x0CF5u
#define TT2_GL_ALPHA8_EXT                 0x803Cu
#define TT2_GL_LUMINANCE8_EXT             0x8040u
#define TT2_GL_LUMINANCE8_ALPHA8_EXT      0x8045u
#define TT2_GL_RGBA8                      0x8058u
#define TT2_GL_BGRA_EXT                   0x80E1u
#define TT2_GL_NUM_EXTENSIONS             0x821Du
#define TT2_GL_R8                         0x8229u
#define TT2_GL_RED                        0x1903u
#define TT2_GL_RG                         0x8227u
#define TT2_GL_RED_INTEGER                0x8D94u
#define TT2_GL_RG_INTEGER                 0x8228u
#define TT2_GL_RGB_INTEGER                0x8D98u
#define TT2_GL_RGBA_INTEGER               0x8D99u
#define TT2_GL_HALF_FLOAT                 0x140Bu
#define TT2_GL_HALF_FLOAT_OES             0x8D61u
#define TT2_GL_UNSIGNED_INT_2_10_10_10_REV 0x8368u
#define TT2_GL_UNSIGNED_INT_24_8          0x84FAu
#define TT2_GL_UNSIGNED_INT_10F_11F_11F_REV 0x8C3Bu
#define TT2_GL_UNSIGNED_INT_5_9_9_9_REV   0x8C3Eu
#define TT2_GL_FLOAT_32_UNSIGNED_INT_24_8_REV 0x8DADu
#define TT2_GL_NUM_PROGRAM_BINARY_FORMATS 0x87FEu
#define TT2_GL_PIXEL_UNPACK_BUFFER        0x88ECu
#define TT2_GL_MAP_READ_BIT               0x0001u

enum {
  PROMO_NONE = 0,
  PROMO_ALPHA,
  PROMO_LUM,
  PROMO_LUM_ALPHA,
  PROMO_R8,
};

/* ----------------------------------------------------- resolved GL pointers */
static void (*r_glPixelStorei)(GLenum, GLint);
static void (*r_glActiveTexture)(GLenum);
static void (*r_glBindTexture)(GLenum, GLuint);
static void (*r_glBindBuffer)(GLenum, GLuint);
static void (*r_glDeleteTextures)(GLsizei, const GLuint *);
static void (*r_glTexStorage2D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
static void (*r_glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
static void (*r_glTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
static void (*r_glCompressedTexImage2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
static void (*r_glCompressedTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLsizei, const void *);
static const GLubyte *(*r_glGetString)(GLenum);
static const GLubyte *(*r_glGetStringi)(GLenum, GLuint);
static void (*r_glGetIntegerv)(GLenum, GLint *);
static GLenum (*r_glGetError)(void);
static void *(*r_glMapBufferRange)(GLenum, GLintptr, GLsizeiptr, GLbitfield);
static GLboolean (*r_glUnmapBuffer)(GLenum);
static void (*r_glClear)(GLbitfield);

#define ENSURE_GL(fn)                                                \
  do {                                                               \
    if (!r_##fn)                                                     \
      r_##fn = (typeof(r_##fn))eglGetProcAddress(#fn);               \
  } while (0)

/* ------------------------------------------- per-thread GL unpack/tex state */
typedef struct {
  int init;
  unsigned active_unit;
  GLuint bound_tex2d[32];
  GLuint unpack_pbo;
  GLint unpack_align;
  GLint unpack_row_len;
  GLint unpack_skip_px;
  GLint unpack_skip_rows;
} GlThreadState;

static _Thread_local GlThreadState g_tl;

static GlThreadState *tl_get(void) {
  if (!g_tl.init) {
    g_tl.init = 1;
    g_tl.unpack_align = 4;
  }
  return &g_tl;
}

/* ---------------------------------------- hash table of promoted 2D tex IDs */
#define TEX_HASH_SZ 8192u
#define TEX_TOMB_KEY 0xFFFFFFFFu

typedef struct {
  uint32_t key; /* 0 = empty, TEX_TOMB_KEY = tombstone, else real GL tex id */
  uint8_t kind;
} TexEntry;

static TexEntry g_tex_ht[TEX_HASH_SZ];
static TexEntry g_tex_copy[TEX_HASH_SZ];
static uint32_t g_tex_ntomb;
static Mutex g_tex_mx;

static inline uint32_t tex_hash(uint32_t k) { return (k * 2654435761u) & (TEX_HASH_SZ - 1u); }

static void tex_ht_rebuild_locked(void) {
  memcpy(g_tex_copy, g_tex_ht, sizeof g_tex_copy);
  memset(g_tex_ht, 0, sizeof g_tex_ht);
  g_tex_ntomb = 0;
  for (uint32_t i = 0; i < TEX_HASH_SZ; i++) {
    uint32_t k = g_tex_copy[i].key;
    if (k == 0 || k == TEX_TOMB_KEY)
      continue;
    for (uint32_t h = tex_hash(k), s = 0; s < TEX_HASH_SZ; s++, h = (h + 1u) & (TEX_HASH_SZ - 1u)) {
      if (g_tex_ht[h].key == 0) {
        g_tex_ht[h] = g_tex_copy[i];
        break;
      }
    }
  }
}

static uint8_t tex_promo_get(GLuint tex) {
  if (tex == 0 || tex == TEX_TOMB_KEY)
    return PROMO_NONE;
  mutexLock(&g_tex_mx);
  uint8_t kind = PROMO_NONE;
  for (uint32_t h = tex_hash(tex), s = 0; s < TEX_HASH_SZ; s++, h = (h + 1u) & (TEX_HASH_SZ - 1u)) {
    uint32_t k = g_tex_ht[h].key;
    if (k == 0)
      break;
    if (k == tex) {
      kind = g_tex_ht[h].kind;
      break;
    }
  }
  mutexUnlock(&g_tex_mx);
  return kind;
}

static void tex_promo_set(GLuint tex, uint8_t kind) {
  if (tex == 0 || tex == TEX_TOMB_KEY)
    return;
  mutexLock(&g_tex_mx);
  if (kind == PROMO_NONE) {
    for (uint32_t h = tex_hash(tex), s = 0; s < TEX_HASH_SZ; s++, h = (h + 1u) & (TEX_HASH_SZ - 1u)) {
      uint32_t k = g_tex_ht[h].key;
      if (k == 0)
        break;
      if (k == tex) {
        g_tex_ht[h].key = TEX_TOMB_KEY;
        g_tex_ht[h].kind = PROMO_NONE;
        g_tex_ntomb++;
        break;
      }
    }
    mutexUnlock(&g_tex_mx);
    return;
  }
  if (g_tex_ntomb > 1024u)
    tex_ht_rebuild_locked();
  uint32_t first_tomb = TEX_HASH_SZ;
  for (uint32_t h = tex_hash(tex), s = 0; s < TEX_HASH_SZ; s++, h = (h + 1u) & (TEX_HASH_SZ - 1u)) {
    uint32_t k = g_tex_ht[h].key;
    if (k == tex) {
      g_tex_ht[h].kind = kind;
      mutexUnlock(&g_tex_mx);
      return;
    }
    if (k == 0) {
      uint32_t dst = first_tomb < TEX_HASH_SZ ? first_tomb : h;
      if (g_tex_ht[dst].key == TEX_TOMB_KEY && g_tex_ntomb > 0)
        g_tex_ntomb--;
      g_tex_ht[dst].key = tex;
      g_tex_ht[dst].kind = kind;
      mutexUnlock(&g_tex_mx);
      return;
    }
    if (k == TEX_TOMB_KEY && first_tomb == TEX_HASH_SZ)
      first_tomb = h;
  }
  mutexUnlock(&g_tex_mx);
}

static GLuint current_tex2d(void) {
  GlThreadState *st = tl_get();
  return st->bound_tex2d[st->active_unit];
}

/* ----------------------------------------------------- GL debug/error helpers */
static int g_gl_log_budget = 128;

static void log_gl_check(const char *tag, GLenum fmt, GLint w, GLint h) {
  if (!dcr_config()->log_gl || g_gl_log_budget <= 0)
    return;
  ENSURE_GL(glGetError);
  if (!r_glGetError)
    return;
  GLenum err = r_glGetError();
  if (err != GL_NO_ERROR) {
    g_gl_log_budget--;
    debugPrintf("[gl-wrap] %s(fmt=0x%x, %dx%d) -> GL error 0x%x\n", tag, (unsigned)fmt, (int)w, (int)h,
                (unsigned)err);
  }
}

/* ------------------------------------------------------ pixel format helpers */
static uint8_t classify_storage_ifmt(GLenum ifmt) {
  switch (ifmt) {
  case TT2_GL_ALPHA8_EXT: return PROMO_ALPHA;
  case TT2_GL_LUMINANCE8_EXT: return PROMO_LUM;
  case TT2_GL_LUMINANCE8_ALPHA8_EXT: return PROMO_LUM_ALPHA;
  case TT2_GL_R8: return PROMO_R8;
  default: return PROMO_NONE;
  }
}

static uint8_t classify_upload(GLint ifmt, GLenum fmt, GLenum type, int *unsized_out) {
  if (type != GL_UNSIGNED_BYTE)
    return PROMO_NONE;
  uint8_t k = PROMO_NONE;
  int unsized = 0;
  if (fmt == GL_ALPHA && ((GLenum)ifmt == GL_ALPHA || (GLenum)ifmt == TT2_GL_ALPHA8_EXT)) {
    k = PROMO_ALPHA;
    unsized = ((GLenum)ifmt == GL_ALPHA);
  } else if (fmt == GL_LUMINANCE && ((GLenum)ifmt == GL_LUMINANCE || (GLenum)ifmt == TT2_GL_LUMINANCE8_EXT)) {
    k = PROMO_LUM;
    unsized = ((GLenum)ifmt == GL_LUMINANCE);
  } else if (fmt == GL_LUMINANCE_ALPHA &&
             ((GLenum)ifmt == GL_LUMINANCE_ALPHA || (GLenum)ifmt == TT2_GL_LUMINANCE8_ALPHA8_EXT)) {
    k = PROMO_LUM_ALPHA;
    unsized = ((GLenum)ifmt == GL_LUMINANCE_ALPHA);
  } else if (fmt == TT2_GL_RED && ((GLenum)ifmt == TT2_GL_RED || (GLenum)ifmt == TT2_GL_R8)) {
    k = PROMO_R8;
    unsized = ((GLenum)ifmt == TT2_GL_RED);
  }
  if (unsized_out)
    *unsized_out = unsized;
  return k;
}

static int kind_src_bpp(uint8_t kind) { return kind == PROMO_LUM_ALPHA ? 2 : 1; }

static int bytes_per_pixel(GLenum fmt, GLenum type) {
  switch (type) {
  case GL_UNSIGNED_SHORT_5_6_5:
  case GL_UNSIGNED_SHORT_4_4_4_4:
  case GL_UNSIGNED_SHORT_5_5_5_1: return 2;
  case TT2_GL_UNSIGNED_INT_2_10_10_10_REV:
  case TT2_GL_UNSIGNED_INT_24_8:
  case TT2_GL_UNSIGNED_INT_10F_11F_11F_REV:
  case TT2_GL_UNSIGNED_INT_5_9_9_9_REV: return 4;
  case TT2_GL_FLOAT_32_UNSIGNED_INT_24_8_REV: return 8;
  default: break;
  }
  int bpc = 0;
  switch (type) {
  case GL_UNSIGNED_BYTE:
  case GL_BYTE: bpc = 1; break;
  case GL_UNSIGNED_SHORT:
  case GL_SHORT:
  case TT2_GL_HALF_FLOAT:
  case TT2_GL_HALF_FLOAT_OES: bpc = 2; break;
  case GL_UNSIGNED_INT:
  case GL_INT:
  case GL_FLOAT: bpc = 4; break;
  default: return 0;
  }
  int chans = 0;
  switch (fmt) {
  case GL_ALPHA:
  case GL_LUMINANCE:
  case TT2_GL_RED:
  case TT2_GL_RED_INTEGER:
  case GL_DEPTH_COMPONENT: chans = 1; break;
  case GL_LUMINANCE_ALPHA:
  case TT2_GL_RG:
  case TT2_GL_RG_INTEGER:
  case GL_DEPTH_STENCIL: chans = 2; break;
  case GL_RGB:
  case TT2_GL_RGB_INTEGER: chans = 3; break;
  case GL_RGBA:
  case TT2_GL_RGBA_INTEGER:
  case TT2_GL_BGRA_EXT: chans = 4; break;
  default: return 0;
  }
  return bpc * chans;
}

static void expand_to_rgba(uint8_t kind, const uint8_t *src, size_t stride, size_t skip_x, size_t skip_y,
                           GLsizei w, GLsizei h, uint8_t *dst) {
  const size_t sbpp = (size_t)kind_src_bpp(kind);
  for (GLsizei y = 0; y < h; y++) {
    const uint8_t *row = src + ((size_t)y + skip_y) * stride + skip_x * sbpp;
    uint8_t *out = dst + (size_t)y * (size_t)w * 4u;
    switch (kind) {
    case PROMO_ALPHA:
      for (GLsizei x = 0; x < w; x++) {
        out[0] = 0;
        out[1] = 0;
        out[2] = 0;
        out[3] = row[x];
        out += 4;
      }
      break;
    case PROMO_LUM:
      for (GLsizei x = 0; x < w; x++) {
        uint8_t v = row[x];
        out[0] = v;
        out[1] = v;
        out[2] = v;
        out[3] = 255;
        out += 4;
      }
      break;
    case PROMO_LUM_ALPHA:
      for (GLsizei x = 0; x < w; x++) {
        uint8_t v = row[x * 2u], a = row[x * 2u + 1u];
        out[0] = v;
        out[1] = v;
        out[2] = v;
        out[3] = a;
        out += 4;
      }
      break;
    case PROMO_R8:
      for (GLsizei x = 0; x < w; x++) {
        out[0] = row[x];
        out[1] = 0;
        out[2] = 0;
        out[3] = 255;
        out += 4;
      }
      break;
    default: break;
    }
  }
}

static void apply_clean_unpack(const GlThreadState *st, int align) {
  ENSURE_GL(glPixelStorei);
  if (!r_glPixelStorei)
    return;
  if (st->unpack_align != align)
    r_glPixelStorei(TT2_GL_UNPACK_ALIGNMENT, align);
  if (st->unpack_row_len != 0)
    r_glPixelStorei(TT2_GL_UNPACK_ROW_LENGTH, 0);
  if (st->unpack_skip_rows != 0)
    r_glPixelStorei(TT2_GL_UNPACK_SKIP_ROWS, 0);
  if (st->unpack_skip_px != 0)
    r_glPixelStorei(TT2_GL_UNPACK_SKIP_PIXELS, 0);
}

static void restore_unpack(const GlThreadState *st, int cur_align) {
  ENSURE_GL(glPixelStorei);
  if (!r_glPixelStorei)
    return;
  if (st->unpack_align != cur_align)
    r_glPixelStorei(TT2_GL_UNPACK_ALIGNMENT, st->unpack_align);
  if (st->unpack_row_len != 0)
    r_glPixelStorei(TT2_GL_UNPACK_ROW_LENGTH, st->unpack_row_len);
  if (st->unpack_skip_rows != 0)
    r_glPixelStorei(TT2_GL_UNPACK_SKIP_ROWS, st->unpack_skip_rows);
  if (st->unpack_skip_px != 0)
    r_glPixelStorei(TT2_GL_UNPACK_SKIP_PIXELS, st->unpack_skip_px);
}

static uint8_t *alloc_expanded_rgba(uint8_t kind, GLsizei w, GLsizei h, const void *pixels,
                                    const GlThreadState *st) {
  if (w <= 0 || h <= 0)
    return NULL;
  if ((uint64_t)w * (uint64_t)h > (64ull << 20))
    return NULL;
  size_t sbpp = (size_t)kind_src_bpp(kind);
  size_t align = (size_t)(st->unpack_align > 0 ? st->unpack_align : 4);
  size_t row_px = st->unpack_row_len > 0 ? (size_t)st->unpack_row_len : (size_t)w;
  size_t skip_px = st->unpack_skip_px > 0 ? (size_t)st->unpack_skip_px : 0;
  size_t skip_rows = st->unpack_skip_rows > 0 ? (size_t)st->unpack_skip_rows : 0;
  size_t raw_row = row_px * sbpp;
  size_t stride = (raw_row + align - 1u) & ~(align - 1u);

  const uint8_t *src = NULL;
  const uint8_t *mapped = NULL;
  if (st->unpack_pbo != 0) {
    ENSURE_GL(glMapBufferRange);
    ENSURE_GL(glUnmapBuffer);
    if (!r_glMapBufferRange || !r_glUnmapBuffer)
      return NULL;
    size_t off = (size_t)(uintptr_t)pixels;
    size_t span = (skip_rows + (size_t)h - 1u) * stride + (skip_px + (size_t)w) * sbpp;
    mapped = (const uint8_t *)r_glMapBufferRange(TT2_GL_PIXEL_UNPACK_BUFFER, 0, (GLsizeiptr)(off + span),
                                                 TT2_GL_MAP_READ_BIT);
    if (!mapped)
      return NULL;
    src = mapped + off;
  } else {
    if (!pixels)
      return NULL;
    src = (const uint8_t *)pixels;
  }

  uint8_t *dst = malloc((size_t)w * (size_t)h * 4u);
  if (dst)
    expand_to_rgba(kind, src, stride, skip_px, skip_rows, w, h, dst);
  if (mapped)
    r_glUnmapBuffer(TT2_GL_PIXEL_UNPACK_BUFFER);
  return dst;
}

static uint8_t *alloc_repacked(const void *pixels, GLsizei w, GLsizei h, int bpp, const GlThreadState *st) {
  if (!pixels || w <= 0 || h <= 0 || bpp <= 0 || st->unpack_pbo != 0)
    return NULL;
  size_t align = (size_t)(st->unpack_align > 0 ? st->unpack_align : 4);
  size_t row_px = st->unpack_row_len > 0 ? (size_t)st->unpack_row_len : (size_t)w;
  size_t skip_px = st->unpack_skip_px > 0 ? (size_t)st->unpack_skip_px : 0;
  size_t skip_rows = st->unpack_skip_rows > 0 ? (size_t)st->unpack_skip_rows : 0;
  size_t stride = (row_px * (size_t)bpp + align - 1u) & ~(align - 1u);
  size_t dst_row = (size_t)w * (size_t)bpp;
  if ((uint64_t)dst_row * (uint64_t)h > (256ull << 20))
    return NULL;
  uint8_t *dst = malloc(dst_row * (size_t)h);
  if (!dst)
    return NULL;
  const uint8_t *src = (const uint8_t *)pixels;
  for (GLsizei y = 0; y < h; y++)
    memcpy(dst + (size_t)y * dst_row,
           src + ((size_t)y + skip_rows) * stride + skip_px * (size_t)bpp, dst_row);
  return dst;
}

/* ----------------------------------------------------- GL wrapper functions */
static void w_glPixelStorei(GLenum pname, GLint param) {
  GlThreadState *st = tl_get();
  switch (pname) {
  case TT2_GL_UNPACK_ALIGNMENT:
    if (param == 1 || param == 2 || param == 4 || param == 8)
      st->unpack_align = param;
    break;
  case TT2_GL_UNPACK_ROW_LENGTH:
    if (param >= 0)
      st->unpack_row_len = param;
    break;
  case TT2_GL_UNPACK_SKIP_ROWS:
    if (param >= 0)
      st->unpack_skip_rows = param;
    break;
  case TT2_GL_UNPACK_SKIP_PIXELS:
    if (param >= 0)
      st->unpack_skip_px = param;
    break;
  default: break;
  }
  r_glPixelStorei(pname, param);
}

static void w_glActiveTexture(GLenum texture) {
  GlThreadState *st = tl_get();
  unsigned u = (unsigned)texture - (unsigned)GL_TEXTURE0;
  if (u < 32u)
    st->active_unit = u;
  r_glActiveTexture(texture);
}

static void w_glBindTexture(GLenum target, GLuint texture) {
  GlThreadState *st = tl_get();
  if (target == GL_TEXTURE_2D)
    st->bound_tex2d[st->active_unit] = texture;
  r_glBindTexture(target, texture);
}

static void w_glBindBuffer(GLenum target, GLuint buffer) {
  GlThreadState *st = tl_get();
  if (target == TT2_GL_PIXEL_UNPACK_BUFFER)
    st->unpack_pbo = buffer;
  r_glBindBuffer(target, buffer);
}

static void w_glDeleteTextures(GLsizei n, const GLuint *textures) {
  if (textures && n > 0) {
    GlThreadState *st = tl_get();
    for (GLsizei i = 0; i < n; i++) {
      GLuint id = textures[i];
      if (!id)
        continue;
      tex_promo_set(id, PROMO_NONE);
      for (unsigned u = 0; u < 32u; u++)
        if (st->bound_tex2d[u] == id)
          st->bound_tex2d[u] = 0;
    }
  }
  r_glDeleteTextures(n, textures);
}

static void log_first_promo(const char *fn, uint8_t kind, GLsizei w, GLsizei h) {
  static int once;
  if (!once++ || (dcr_config()->log_gl && g_gl_log_budget > 0)) {
    if (once > 1)
      g_gl_log_budget--;
    debugPrintf("[gl-wrap] %s promoted 1ch/2ch kind=%u (%dx%d) -> RGBA8\n", fn, (unsigned)kind, (int)w, (int)h);
  }
}

static void w_glTexStorage2D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width,
                             GLsizei height) {
  if (target == GL_TEXTURE_2D) {
    uint8_t kind = classify_storage_ifmt(internalformat);
    GLuint tex = current_tex2d();
    tex_promo_set(tex, kind);
    if (kind != PROMO_NONE) {
      log_first_promo("glTexStorage2D", kind, width, height);
      r_glTexStorage2D(target, levels, TT2_GL_RGBA8, width, height);
      log_gl_check("glTexStorage2D(RGBA8)", TT2_GL_RGBA8, width, height);
      return;
    }
  }
  r_glTexStorage2D(target, levels, internalformat, width, height);
  log_gl_check("glTexStorage2D", internalformat, width, height);
}

static void w_glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                           GLint border, GLenum format, GLenum type, const void *pixels) {
  GlThreadState *st = tl_get();
  if (target == GL_TEXTURE_2D) {
    int unsized = 0;
    uint8_t kind = classify_upload(internalformat, format, type, &unsized);
    GLuint tex = current_tex2d();
    if (level == 0)
      tex_promo_set(tex, kind);
    else if (kind == PROMO_NONE)
      kind = tex_promo_get(tex);

    if (kind != PROMO_NONE) {
      log_first_promo("glTexImage2D", kind, width, height);
      GLint dst_ifmt = unsized ? (GLint)GL_RGBA : (GLint)TT2_GL_RGBA8;
      if (!pixels && st->unpack_pbo == 0) {
        r_glTexImage2D(target, level, dst_ifmt, width, height, border, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        log_gl_check("glTexImage2D(RGBA-null)", (GLenum)dst_ifmt, width, height);
        return;
      }
      uint8_t *tmp = alloc_expanded_rgba(kind, width, height, pixels, st);
      if (tmp) {
        GLuint saved_pbo = st->unpack_pbo;
        if (saved_pbo != 0) {
          ENSURE_GL(glBindBuffer);
          if (r_glBindBuffer)
            r_glBindBuffer(TT2_GL_PIXEL_UNPACK_BUFFER, 0);
        }
        apply_clean_unpack(st, 4);
        r_glTexImage2D(target, level, dst_ifmt, width, height, border, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
        restore_unpack(st, 4);
        if (saved_pbo != 0 && r_glBindBuffer)
          r_glBindBuffer(TT2_GL_PIXEL_UNPACK_BUFFER, saved_pbo);
        free(tmp);
        log_gl_check("glTexImage2D(RGBA-exp)", (GLenum)dst_ifmt, width, height);
        return;
      }
    }
  }

  if (pixels && st->unpack_pbo == 0 && width > 0 && height > 0 &&
      (st->unpack_row_len != 0 || st->unpack_skip_px != 0 || st->unpack_skip_rows != 0)) {
    int bpp = bytes_per_pixel(format, type);
    uint8_t *tmp = alloc_repacked(pixels, width, height, bpp, st);
    if (tmp) {
      apply_clean_unpack(st, 1);
      r_glTexImage2D(target, level, internalformat, width, height, border, format, type, tmp);
      restore_unpack(st, 1);
      free(tmp);
      log_gl_check("glTexImage2D(repack)", (GLenum)internalformat, width, height);
      return;
    }
  }

  r_glTexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
  log_gl_check("glTexImage2D", (GLenum)internalformat, width, height);
}

static void w_glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width,
                              GLsizei height, GLenum format, GLenum type, const void *pixels) {
  GlThreadState *st = tl_get();
  if (target == GL_TEXTURE_2D && width > 0 && height > 0 && (pixels || st->unpack_pbo != 0)) {
    uint8_t kind = tex_promo_get(current_tex2d());
    if (kind != PROMO_NONE && type == GL_UNSIGNED_BYTE) {
      uint8_t *tmp = alloc_expanded_rgba(kind, width, height, pixels, st);
      if (tmp) {
        GLuint saved_pbo = st->unpack_pbo;
        if (saved_pbo != 0) {
          ENSURE_GL(glBindBuffer);
          if (r_glBindBuffer)
            r_glBindBuffer(TT2_GL_PIXEL_UNPACK_BUFFER, 0);
        }
        apply_clean_unpack(st, 4);
        r_glTexSubImage2D(target, level, xoffset, yoffset, width, height, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
        restore_unpack(st, 4);
        if (saved_pbo != 0 && r_glBindBuffer)
          r_glBindBuffer(TT2_GL_PIXEL_UNPACK_BUFFER, saved_pbo);
        free(tmp);
        log_gl_check("glTexSubImage2D(RGBA-exp)", format, width, height);
        return;
      }
    }
  }

  if (pixels && st->unpack_pbo == 0 && width > 0 && height > 0) {
    int bpp = bytes_per_pixel(format, type);
    int need = (st->unpack_row_len != 0 || st->unpack_skip_px != 0 || st->unpack_skip_rows != 0 ||
                (bpp > 0 && bpp < 4 && st->unpack_align != 1));
    if (need && bpp > 0) {
      uint8_t *tmp = alloc_repacked(pixels, width, height, bpp, st);
      if (tmp) {
        apply_clean_unpack(st, 1);
        r_glTexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, tmp);
        restore_unpack(st, 1);
        free(tmp);
        log_gl_check("glTexSubImage2D(repack)", format, width, height);
        return;
      }
    }
  }

  r_glTexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels);
  log_gl_check("glTexSubImage2D", format, width, height);
}

static void w_glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat, GLsizei width,
                                     GLsizei height, GLint border, GLsizei imageSize, const void *data) {
  if (target == GL_TEXTURE_2D && level == 0)
    tex_promo_set(current_tex2d(), PROMO_NONE);
  r_glCompressedTexImage2D(target, level, internalformat, width, height, border, imageSize, data);
  log_gl_check("glCompressedTexImage2D", internalformat, width, height);
}

static void w_glCompressedTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset,
                                        GLsizei width, GLsizei height, GLenum format, GLsizei imageSize,
                                        const void *data) {
  r_glCompressedTexSubImage2D(target, level, xoffset, yoffset, width, height, format, imageSize, data);
  log_gl_check("glCompressedTexSubImage2D", format, width, height);
}

/* ------------------------------------------- extension & shader binary mask */
#define MAX_EXT_TOKENS 512
static Mutex g_ext_mx;
static int g_ext_ready;
static char g_ext_str[16384];
static char g_ext_tok_buf[16384];
static const char *g_ext_tok[MAX_EXT_TOKENS];
static GLint g_ext_count;

static int ext_match(const char *s, size_t len, const char *lit, size_t lit_len) {
  return len == lit_len && memcmp(s, lit, lit_len) == 0;
}

static int ext_blocked(const char *s, size_t len) {
  static const char a[] = "GL_OES_get_program_binary";
  static const char b[] = "GL_EXT_unpack_subimage";
  return ext_match(s, len, a, sizeof(a) - 1) || ext_match(s, len, b, sizeof(b) - 1);
}

static void ensure_ext_cache(void) {
  mutexLock(&g_ext_mx);
  if (g_ext_ready) {
    mutexUnlock(&g_ext_mx);
    return;
  }
  ENSURE_GL(glGetString);
  ENSURE_GL(glGetStringi);
  ENSURE_GL(glGetIntegerv);

  size_t str_pos = 0, tok_pos = 0;
  GLint num_raw = 0;
  int used_indexed = 0;
  if (r_glGetStringi && r_glGetIntegerv) {
    r_glGetIntegerv(TT2_GL_NUM_EXTENSIONS, &num_raw);
    if (num_raw > 0) {
      used_indexed = 1;
      for (GLint i = 0; i < num_raw; i++) {
        const char *ext = (const char *)r_glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (!ext)
          continue;
        size_t len = strlen(ext);
        if (ext_blocked(ext, len))
          continue;
        if (g_ext_count < MAX_EXT_TOKENS && tok_pos + len + 1 <= sizeof g_ext_tok_buf) {
          memcpy(g_ext_tok_buf + tok_pos, ext, len + 1);
          g_ext_tok[g_ext_count++] = g_ext_tok_buf + tok_pos;
          tok_pos += len + 1;
        }
        if (str_pos + (str_pos ? 1 : 0) + len + 1 <= sizeof g_ext_str) {
          if (str_pos)
            g_ext_str[str_pos++] = ' ';
          memcpy(g_ext_str + str_pos, ext, len);
          str_pos += len;
        }
      }
      g_ext_str[str_pos] = 0;
    }
  }
  if (!used_indexed && r_glGetString) {
    const char *raw = (const char *)r_glGetString(GL_EXTENSIONS);
    if (raw) {
      const char *p = raw;
      while (*p) {
        while (*p == ' ')
          p++;
        if (!*p)
          break;
        const char *e = p;
        while (*e && *e != ' ')
          e++;
        size_t len = (size_t)(e - p);
        if (!ext_blocked(p, len)) {
          if (g_ext_count < MAX_EXT_TOKENS && tok_pos + len + 1 <= sizeof g_ext_tok_buf) {
            memcpy(g_ext_tok_buf + tok_pos, p, len);
            g_ext_tok_buf[tok_pos + len] = 0;
            g_ext_tok[g_ext_count++] = g_ext_tok_buf + tok_pos;
            tok_pos += len + 1;
          }
          if (str_pos + (str_pos ? 1 : 0) + len + 1 <= sizeof g_ext_str) {
            if (str_pos)
              g_ext_str[str_pos++] = ' ';
            memcpy(g_ext_str + str_pos, p, len);
            str_pos += len;
          }
        }
        p = e;
      }
      g_ext_str[str_pos] = 0;
    }
  }
  g_ext_ready = 1;
  debugPrintf("[gl-wrap] active: 1ch/2ch->RGBA8 promotion, clean unpack, masked %d exts (count=%d)\n",
              (int)(num_raw > g_ext_count ? num_raw - g_ext_count : 0), (int)g_ext_count);
  mutexUnlock(&g_ext_mx);
}

static const GLubyte *w_glGetString(GLenum name) {
  if (name == GL_EXTENSIONS) {
    ensure_ext_cache();
    return (const GLubyte *)g_ext_str;
  }
  return r_glGetString(name);
}

static const GLubyte *w_glGetStringi(GLenum name, GLuint index) {
  if (name == GL_EXTENSIONS) {
    ensure_ext_cache();
    if ((GLint)index >= 0 && (GLint)index < g_ext_count)
      return (const GLubyte *)g_ext_tok[index];
  }
  return r_glGetStringi ? r_glGetStringi(name, index) : NULL;
}

static void w_glClear(GLbitfield mask) {
  r_glClear(mask);
  su_vp_on_gl_clear((unsigned)mask);
}

static void w_glGetIntegerv(GLenum pname, GLint *params) {
  if (!params) {
    r_glGetIntegerv(pname, params);
    return;
  }
  if (pname == TT2_GL_NUM_PROGRAM_BINARY_FORMATS) {
    *params = 0;
    return;
  }
  if (pname == TT2_GL_NUM_EXTENSIONS) {
    ensure_ext_cache();
    *params = g_ext_count;
    return;
  }
  r_glGetIntegerv(pname, params);
}

uintptr_t port_gl_wrap(const char *name, uintptr_t real) {
  if (!name || !real)
    return 0;
#define W(fn)                                \
  if (strcmp(name, #fn) == 0) {              \
    r_##fn = (typeof(r_##fn))real;           \
    return (uintptr_t)w_##fn;                \
  }
  W(glPixelStorei)
  W(glActiveTexture)
  W(glBindTexture)
  W(glBindBuffer)
  W(glDeleteTextures)
  W(glTexStorage2D)
  W(glTexImage2D)
  W(glTexSubImage2D)
  W(glCompressedTexImage2D)
  W(glCompressedTexSubImage2D)
  W(glGetString)
  W(glGetStringi)
  W(glGetIntegerv)
  W(glClear)
#undef W
  return 0;
}

#endif /* DCR_GL_MESA */
