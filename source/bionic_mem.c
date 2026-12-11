/* bionic_mem.c -- mmap and friends for the bionic ABI, plus the code-aware
 * memory primitives (Mini Titanes 2 override).
 *
 * Overrides runtime/source/bionic_mem.c to:
 *   - route large mappings (>= 1 MiB) to a dedicated coalescing free-span pool
 *     carved in source/nx_init.c, preventing Unity/IL2CPP large buffers from
 *     fragmenting dlmalloc (used by nouveau_bo_new);
 *   - purge the shared APK/OBB RAM cache and retry if a heap memalign fails.
 * MIT.
 */
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#include "bionic.h"
#include "bionic_io.h"
#include "codespace.h"
#include "error.h"
#include "tt2_mem.h"
#include "util.h"

/* =============================== large-mmap pool =========================== */
#define MAX_LARGE_SPANS 512
#define LARGE_MMAP_MIN (1u << 20)

typedef struct {
  uintptr_t addr;
  size_t len;
} LargeSpan;

static LargeSpan g_large_free[MAX_LARGE_SPANS];
static int g_nlarge_free;
static int g_large_inited;
static size_t g_large_used;
static Mutex g_large_lock;

static void large_init_locked(void) {
  if (g_large_inited)
    return;
  g_large_inited = 1;
  uintptr_t base = tt2_large_pool_base();
  size_t sz = tt2_large_pool_size();
  if (base && sz) {
    g_large_free[0].addr = base;
    g_large_free[0].len = sz;
    g_nlarge_free = 1;
  }
}

static int large_owns(uintptr_t addr) {
  uintptr_t base = tt2_large_pool_base();
  size_t sz = tt2_large_pool_size();
  return sz > 0 && addr >= base && addr < base + sz;
}

static void *large_alloc(size_t len) {
  mutexLock(&g_large_lock);
  large_init_locked();
  if (!tt2_large_pool_size()) {
    mutexUnlock(&g_large_lock);
    return NULL;
  }
  int best = -1;
  for (int i = 0; i < g_nlarge_free; i++) {
    if (g_large_free[i].len >= len &&
        (best < 0 || g_large_free[i].len < g_large_free[best].len))
      best = i;
  }
  if (best < 0) {
    mutexUnlock(&g_large_lock);
    return NULL;
  }
  uintptr_t addr = g_large_free[best].addr;
  if (g_large_free[best].len == len) {
    for (int i = best; i < g_nlarge_free - 1; i++)
      g_large_free[i] = g_large_free[i + 1];
    g_nlarge_free--;
  } else {
    g_large_free[best].addr += len;
    g_large_free[best].len -= len;
  }
  g_large_used += len;
  mutexUnlock(&g_large_lock);
  return (void *)addr;
}

static void large_free(uintptr_t addr, size_t len) {
  mutexLock(&g_large_lock);
  large_init_locked();
  if (g_large_used >= len)
    g_large_used -= len;
  else
    g_large_used = 0;

  int pos = 0;
  while (pos < g_nlarge_free && g_large_free[pos].addr < addr)
    pos++;

  int merge_left = pos > 0 && (g_large_free[pos - 1].addr + g_large_free[pos - 1].len == addr);
  int merge_right = pos < g_nlarge_free && (addr + len == g_large_free[pos].addr);

  if (merge_left && merge_right) {
    g_large_free[pos - 1].len += len + g_large_free[pos].len;
    for (int i = pos; i < g_nlarge_free - 1; i++)
      g_large_free[i] = g_large_free[i + 1];
    g_nlarge_free--;
  } else if (merge_left) {
    g_large_free[pos - 1].len += len;
  } else if (merge_right) {
    g_large_free[pos].addr = addr;
    g_large_free[pos].len += len;
  } else if (g_nlarge_free < MAX_LARGE_SPANS) {
    for (int i = g_nlarge_free; i > pos; i--)
      g_large_free[i] = g_large_free[i - 1];
    g_large_free[pos].addr = addr;
    g_large_free[pos].len = len;
    g_nlarge_free++;
  }
  mutexUnlock(&g_large_lock);
}

void tt2_large_pool_stats(size_t *total_out, size_t *used_out, size_t *largest_free_out) {
  mutexLock(&g_large_lock);
  large_init_locked();
  size_t max_free = 0;
  for (int i = 0; i < g_nlarge_free; i++)
    if (g_large_free[i].len > max_free)
      max_free = g_large_free[i].len;
  if (total_out)
    *total_out = tt2_large_pool_size();
  if (used_out)
    *used_out = g_large_used;
  if (largest_free_out)
    *largest_free_out = max_free;
  mutexUnlock(&g_large_lock);
}

/* =============================== mapping table ============================= */
typedef struct {
  uintptr_t addr;
  size_t len;
  int exec;
} Mapping;

#define MAX_MAPPINGS 4096
static Mapping g_maps[MAX_MAPPINGS];
static int g_nmaps;
static Mutex g_map_lock;
static u64 g_mapped_bytes;

static int map_find(uintptr_t a) {
  for (int i = 0; i < g_nmaps; i++)
    if (a >= g_maps[i].addr && a < g_maps[i].addr + g_maps[i].len)
      return i;
  return -1;
}

static void map_add(uintptr_t a, size_t len, int exec) {
  mutexLock(&g_map_lock);
  if (g_nmaps < MAX_MAPPINGS) {
    g_maps[g_nmaps++] = (Mapping){a, len, exec};
    g_mapped_bytes += len;
  } else {
    static int warned;
    if (!warned++)
      debugPrintf("[mmap] mapping table full; munmap of later mappings will leak\n");
  }
  mutexUnlock(&g_map_lock);
}

__attribute__((weak)) void *b_mmap(void *addr, size_t len, int prot, int flags, int fd, b_off_t off) {
  if (!len) {
    b_set_errno(L_EINVAL);
    return L_MAP_FAILED;
  }
  size_t alen = (len + 0xFFF) & ~0xFFFu;

  if ((flags & L_MAP_FIXED) && addr) {
    mutexLock(&g_map_lock);
    int i = map_find((uintptr_t)addr);
    mutexUnlock(&g_map_lock);
    if (i >= 0) {
      if (flags & L_MAP_ANONYMOUS)
        memset(addr, 0, len);
      else if (fd >= 0)
        b_pread_all(fd, addr, len, off);
      return addr;
    }
    debugPrintf("[mmap] MAP_FIXED at unknown %p (%u KB) refused\n", addr, (unsigned)(len >> 10));
    b_set_errno(L_EINVAL);
    return L_MAP_FAILED;
  }

  if ((flags & L_MAP_ANONYMOUS) || (prot & L_PROT_EXEC)) {
    void *c = cs_mmap(len, prot, __builtin_return_address(0));
    if (c) {
      if (!(flags & L_MAP_ANONYMOUS) && fd >= 0) {
        char *w = cs_rw_alias(c, alen);
        size_t got = b_pread_all(fd, w, len, off);
        if (got < alen)
          memset(w + got, 0, alen - got);
      }
      return c;
    }
  }

  void *p = NULL;
  int from_large_pool = 0;
  int exec = (prot & L_PROT_EXEC) != 0;
  if (exec) {
    static int warned;
    if (warned++ < 8)
      debugPrintf("[mmap] executable mapping (%u KB) from %p: code there will not execute on "
                  "hardware\n", (unsigned)(alen >> 10), __builtin_return_address(0));
  }
  if (!exec && alen >= LARGE_MMAP_MIN) {
    p = large_alloc(alen);
    if (p)
      from_large_pool = 1;
  }
  if (!p) {
    p = memalign(0x1000, alen);
    if (!p) {
      size_t freed = dcr_apkcache_purge();
      if (freed > 0) {
        p = memalign(0x1000, alen);
        if (p)
          debugPrintf("[mmap] %u MB recovered after purging %u MB from file cache\n",
                      (unsigned)(alen >> 20), (unsigned)(freed >> 20));
      }
    }
  }
  if (p && (flags & L_MAP_ANONYMOUS))
    memset(p, 0, alen);
  if (!p) {
    debugPrintf("[mmap] out of memory for %u KB (prot %d)\n", (unsigned)(alen >> 10), prot);
    b_set_errno(L_ENOMEM);
    return L_MAP_FAILED;
  }
  if (!(flags & L_MAP_ANONYMOUS) && fd >= 0) {
    size_t got = b_pread_all(fd, p, len, off);
    if (got < alen)
      memset((char *)p + got, 0, alen - got);
  }
  if (alen >= (16u << 20))
    debugPrintf("[mmap] large mapping %u MB prot=%d flags=0x%x -> %p (%s)\n", (unsigned)(alen >> 20),
                prot, flags, p, from_large_pool ? "large-pool" : "heap");
  map_add((uintptr_t)p, alen, exec);
  return p;
}

__attribute__((weak)) int b_munmap(void *addr, size_t len) {
  if (cs_munmap(addr, len))
    return 0;
  mutexLock(&g_map_lock);
  int i = map_find((uintptr_t)addr);
  if (i < 0) {
    mutexUnlock(&g_map_lock);
    return 0;
  }
  Mapping m = g_maps[i];
  if ((uintptr_t)addr != m.addr || ((len + 0xFFF) & ~0xFFFu) < m.len) {
    mutexUnlock(&g_map_lock);
    return 0;
  }
  g_maps[i] = g_maps[--g_nmaps];
  g_mapped_bytes -= m.len;
  mutexUnlock(&g_map_lock);
  if (large_owns(m.addr))
    large_free(m.addr, m.len);
  else
    free(addr);
  return 0;
}

__attribute__((weak)) void *b_mremap(void *old, size_t old_len, size_t new_len, int flags, ...) {
  if (new_len <= old_len)
    return old;
  if (!(flags & L_MREMAP_MAYMOVE)) {
    b_set_errno(L_ENOMEM);
    return L_MAP_FAILED;
  }
  mutexLock(&g_map_lock);
  int i = map_find((uintptr_t)old);
  int exec = i >= 0 ? g_maps[i].exec : 0;
  mutexUnlock(&g_map_lock);
  void *n = b_mmap(NULL, new_len, L_PROT_READ | L_PROT_WRITE | (exec ? L_PROT_EXEC : 0),
                   L_MAP_PRIVATE | L_MAP_ANONYMOUS, -1, 0);
  if (n == L_MAP_FAILED)
    return n;
  memcpy(cs_rw_alias(n, new_len), old, old_len);
  b_munmap(old, old_len);
  return n;
}

__attribute__((weak)) int b_mprotect(void *addr, size_t len, int prot) {
  if (cs_mprotect(addr, len, prot, __builtin_return_address(0)))
    return 0;
  if (prot & L_PROT_EXEC) {
    static int warned;
    if (warned++ < 8)
      debugPrintf("[mmap] mprotect(%p, %u, EXEC) from %p outside the game's code -- code there "
                  "will not execute on hardware\n",
                  addr, (unsigned)len, __builtin_return_address(0));
  }
  return 0;
}

int b_madvise(void *addr, size_t len, int advice) { return 0; }

__attribute__((weak)) u64 b_mmap_bytes(void) { return g_mapped_bytes; }

/* ======================== code-aware memory primitives ===================== */
__attribute__((weak)) void *b_memcpy(void *d, const void *s, size_t n) {
  if (__builtin_expect(g_cs_armed, 0) && cs_write(d, s, n, 0, 0))
    return d;
  return memcpy(d, s, n);
}

__attribute__((weak)) void *b_memmove(void *d, const void *s, size_t n) {
  if (__builtin_expect(g_cs_armed, 0) && cs_write(d, s, n, 0, 1))
    return d;
  return memmove(d, s, n);
}

__attribute__((weak)) void *b_memset(void *d, int c, size_t n) {
  if (__builtin_expect(g_cs_armed, 0) && cs_write(d, NULL, n, c, 2))
    return d;
  return memset(d, c, n);
}

void *b___memcpy_chk(void *d, const void *s, size_t n, size_t dlen) {
  if (n > dlen)
    fatal_error("__memcpy_chk: %u bytes into a %u-byte buffer (from %p)", (unsigned)n,
                (unsigned)dlen, __builtin_return_address(0));
  return b_memcpy(d, s, n);
}
void *b___memmove_chk(void *d, const void *s, size_t n, size_t dlen) {
  if (n > dlen)
    fatal_error("__memmove_chk: %u bytes into a %u-byte buffer (from %p)", (unsigned)n,
                (unsigned)dlen, __builtin_return_address(0));
  return b_memmove(d, s, n);
}
void *b___memset_chk(void *d, int c, size_t n, size_t dlen) {
  if (n > dlen)
    fatal_error("__memset_chk: %u bytes into a %u-byte buffer (from %p)", (unsigned)n,
                (unsigned)dlen, __builtin_return_address(0));
  return b_memset(d, c, n);
}

void b___aeabi_memcpy(void *d, const void *s, size_t n) { b_memcpy(d, s, n); }
void b___aeabi_memmove(void *d, const void *s, size_t n) { b_memmove(d, s, n); }
void b___aeabi_memset(void *d, size_t n, int c) { b_memset(d, c, n); }
void b___aeabi_memclr(void *d, size_t n) { b_memset(d, 0, n); }
void b___aeabi_memcpy4(void *d, const void *s, size_t n) __attribute__((alias("b___aeabi_memcpy")));
void b___aeabi_memcpy8(void *d, const void *s, size_t n) __attribute__((alias("b___aeabi_memcpy")));
void b___aeabi_memmove4(void *d, const void *s, size_t n) __attribute__((alias("b___aeabi_memmove")));
void b___aeabi_memmove8(void *d, const void *s, size_t n) __attribute__((alias("b___aeabi_memmove")));
void b___aeabi_memset4(void *d, size_t n, int c) __attribute__((alias("b___aeabi_memset")));
void b___aeabi_memset8(void *d, size_t n, int c) __attribute__((alias("b___aeabi_memset")));
void b___aeabi_memclr4(void *d, size_t n) __attribute__((alias("b___aeabi_memclr")));
void b___aeabi_memclr8(void *d, size_t n) __attribute__((alias("b___aeabi_memclr")));
