/* dcr_apkcache.c -- APK and OBB bytes kept in a shared RAM block cache
 * (Mini Titanes 2 override).
 *
 * Overrides runtime/source/dcr_apkcache.c to:
 *   - cache reads from both game.apk (slot 0) and *.obb expansion files
 *     (slots 1..3, such as main.198.com.turner.ttgfigures2.obb) using a
 *     single shared 128 KB LRU block pool capped by RT_APKCACHE_MAX_BLOCKS
 *     and RT_APKCACHE_KEEP_FREE headroom in dlmalloc;
 *   - allow purging the entire block cache on memory pressure (OOM retry in
 *     b_mmap / nouveau_bo_new).
 * MIT.
 */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <switch.h>
#include <sys/types.h>

#include "dcr_apkcache.h"
#include "nx_init.h"
#include "rt_settings.h"
#include "tt2_mem.h"
#include "util.h"

#define BLK_SHIFT 17 /* 128 KB */
#define BLK (1u << BLK_SHIFT)
#ifndef RT_APKCACHE_MAX_BLOCKS
#define RT_APKCACHE_MAX_BLOCKS 1024
#endif
#ifndef RT_APKCACHE_KEEP_FREE
#define RT_APKCACHE_KEEP_FREE (384u << 20)
#endif
#define MAX_BLOCKS RT_APKCACHE_MAX_BLOCKS
#define KEEP_FREE RT_APKCACHE_KEEP_FREE
#define HASH 4096
#define MAX_CACHE_FILES 4
_Static_assert(MAX_BLOCKS < HASH && (HASH & (HASH - 1)) == 0,
               "RT_APKCACHE_MAX_BLOCKS must stay below the power-of-2 hash table");

typedef struct {
  uint32_t key, len, stamp;
  uint8_t *data;
} Block;

typedef struct {
  char path[512];
  FsFile file;
  int state; /* 0 not tried, 1 ready, -1 unavailable */
  uint64_t size;
} CacheFile;

static Block g_blk[MAX_BLOCKS];
static int g_nblk;
static int16_t g_hash[HASH]; /* block key -> slot + 1, 0 = empty (linear probing) */
static CacheFile g_files[MAX_CACHE_FILES];
static Mutex g_mx;
static uint32_t g_clock;
static uint64_t g_hit, g_miss, g_direct;

static inline uint32_t make_key(int slot, uint32_t idx) {
  return ((uint32_t)slot << 28) | (idx & 0x0FFFFFFFu);
}

static int has_obb_ext(const char *p) {
  size_t n = strlen(p);
  return n >= 4 && !strcasecmp(p + n - 4, ".obb");
}

void dcr_apkcache_set_path(const char *real) {
  mutexLock(&g_mx);
  snprintf(g_files[0].path, sizeof g_files[0].path, "%s", real ? real : "");
  mutexUnlock(&g_mx);
}

int dcr_apkcache_is_apk(const char *real) {
  return g_files[0].path[0] && real && !strcmp(real, g_files[0].path);
}

int dcr_apkcache_match(const char *real) {
  if (!real || !real[0])
    return -1;
  mutexLock(&g_mx);
  for (int i = 0; i < MAX_CACHE_FILES; i++) {
    if (g_files[i].path[0] && !strcasecmp(real, g_files[i].path)) {
      mutexUnlock(&g_mx);
      return i;
    }
  }
  int slot = -1;
  if (has_obb_ext(real)) {
    for (int i = 1; i < MAX_CACHE_FILES; i++) {
      if (!g_files[i].path[0]) {
        snprintf(g_files[i].path, sizeof g_files[i].path, "%s", real);
        slot = i;
        break;
      }
    }
  }
  mutexUnlock(&g_mx);
  return slot;
}

static int open_slot(int slot) {
  if (slot < 0 || slot >= MAX_CACHE_FILES)
    return 0;
  CacheFile *cf = &g_files[slot];
  if (cf->state)
    return cf->state > 0;
  cf->state = -1;
  if (!cf->path[0])
    return 0;
  FsFileSystem *fs = fsdevGetDeviceFileSystem("sdmc");
  const char *p = strncmp(cf->path, "sdmc:", 5) ? cf->path : cf->path + 5;
  s64 size = 0;
  Result rc = fs ? fsFsOpenFile(fs, p, FsOpenMode_Read, &cf->file)
                 : MAKERESULT(Module_Libnx, LibnxError_NotFound);
  if (R_FAILED(rc)) {
    debugPrintf("[apk] %s is not cached (open 0x%x): read from the card as it is\n", cf->path,
                (unsigned)rc);
    return 0;
  }
  if (R_FAILED(fsFileGetSize(&cf->file, &size)) || size <= 0) {
    fsFileClose(&cf->file);
    return 0;
  }
  cf->size = (uint64_t)size;
  cf->state = 1;
  const char *base = strrchr(cf->path, '/');
  base = base ? base + 1 : cf->path;
  debugPrintf("[apk] reads of %s (%llu MB) are cached in RAM (shared pool up to %u MB)\n", base,
              (unsigned long long)(cf->size >> 20), (unsigned)((MAX_BLOCKS * (uint64_t)BLK) >> 20));
  return 1;
}

static int find_key(uint32_t key) {
  uint32_t mask = HASH - 1;
  for (uint32_t h = (key * 2654435761u) & mask, k = 0; k < HASH; k++, h = (h + 1) & mask) {
    if (!g_hash[h])
      return -1;
    if (g_blk[g_hash[h] - 1].key == key)
      return g_hash[h] - 1;
  }
  return -1;
}

static void hash_rebuild(void) {
  uint32_t mask = HASH - 1;
  memset(g_hash, 0, sizeof g_hash);
  for (int i = 0; i < g_nblk; i++)
    for (uint32_t h = (g_blk[i].key * 2654435761u) & mask, k = 0; k < HASH; k++, h = (h + 1) & mask)
      if (!g_hash[h]) {
        g_hash[h] = (int16_t)(i + 1);
        break;
      }
}

static int slot_for_new(void) {
  if (g_nblk < MAX_BLOCKS) {
    struct mallinfo mi = mallinfo();
    uint64_t heap = g_nxinit.heap ? g_nxinit.heap : (992ull << 20);
    if ((uint64_t)(uint32_t)mi.uordblks + BLK + KEEP_FREE <= heap) {
      uint8_t *d = malloc(BLK);
      if (d) {
        g_blk[g_nblk].data = d;
        g_blk[g_nblk].key = ~0u;
        return g_nblk++;
      }
    }
  }
  if (!g_nblk)
    return -1;
  int lru = 0;
  for (int i = 1; i < g_nblk; i++)
    if (g_blk[i].stamp < g_blk[lru].stamp)
      lru = i;
  return lru;
}

static Block *get_block(int slot, uint32_t idx) {
  uint32_t key = make_key(slot, idx);
  int i = find_key(key);
  if (i >= 0) {
    g_blk[i].stamp = ++g_clock;
    return &g_blk[i];
  }
  i = slot_for_new();
  if (i < 0)
    return NULL;
  Block *b = &g_blk[i];
  CacheFile *cf = &g_files[slot];
  u64 got = 0;
  uint64_t off = (uint64_t)idx << BLK_SHIFT;
  size_t want = off + BLK <= cf->size ? BLK : (size_t)(cf->size - off);
  int was = b->key != ~0u;
  b->key = ~0u;
  if (R_FAILED(fsFileRead(&cf->file, (s64)off, b->data, want, FsReadOption_None, &got)) || got != want) {
    if (was)
      hash_rebuild();
    return NULL;
  }
  b->key = key;
  b->len = (uint32_t)want;
  b->stamp = ++g_clock;
  hash_rebuild();
  return b;
}

long long dcr_apkcache_size(void) {
  mutexLock(&g_mx);
  long long r = open_slot(0) ? (long long)g_files[0].size : -1;
  mutexUnlock(&g_mx);
  return r;
}

ssize_t dcr_apkcache_read_slot(int slot, uint64_t off, void *buf, size_t n) {
  mutexLock(&g_mx);
  if (!open_slot(slot)) {
    mutexUnlock(&g_mx);
    return -1;
  }
  CacheFile *cf = &g_files[slot];
  if (off >= cf->size) {
    mutexUnlock(&g_mx);
    return 0;
  }
  if (n > cf->size - off)
    n = (size_t)(cf->size - off);
  size_t done = 0;
  while (done < n) {
    uint64_t pos = off + done;
    uint32_t idx = (uint32_t)(pos >> BLK_SHIFT), in = (uint32_t)(pos & (BLK - 1));
    int hit = find_key(make_key(slot, idx)) >= 0;
    Block *b = get_block(slot, idx);
    if (!b)
      break;
    size_t k = b->len > in ? b->len - in : 0;
    if (k > n - done)
      k = n - done;
    if (!k)
      break;
    memcpy((uint8_t *)buf + done, b->data + in, k);
    done += k;
    if (hit)
      g_hit += k;
    else
      g_miss += k;
  }
  if (done < n) {
    u64 got = 0;
    if (R_SUCCEEDED(fsFileRead(&cf->file, (s64)(off + done), (uint8_t *)buf + done, n - done,
                               FsReadOption_None, &got))) {
      done += (size_t)got;
      g_direct += got;
    }
  }
  mutexUnlock(&g_mx);
  return (ssize_t)done;
}

ssize_t dcr_apkcache_read(uint64_t off, void *buf, size_t n) {
  return dcr_apkcache_read_slot(0, off, buf, n);
}

size_t dcr_apkcache_purge(void) {
  mutexLock(&g_mx);
  size_t freed = (size_t)g_nblk * BLK;
  for (int i = 0; i < g_nblk; i++) {
    free(g_blk[i].data);
    g_blk[i].data = NULL;
    g_blk[i].key = ~0u;
  }
  g_nblk = 0;
  memset(g_hash, 0, sizeof g_hash);
  mutexUnlock(&g_mx);
  if (freed > 0)
    debugPrintf("[apk] purged %u MB from file cache (memory pressure)\n", (unsigned)(freed >> 20));
  return freed;
}

void dcr_apkcache_report(void) {
  int any = 0;
  for (int i = 0; i < MAX_CACHE_FILES; i++)
    if (g_files[i].state > 0)
      any = 1;
  if (!any)
    return;
  struct mallinfo mi = mallinfo();
  size_t lp_total = 0, lp_used = 0, lp_free = 0;
  tt2_large_pool_stats(&lp_total, &lp_used, &lp_free);
  debugPrintf("[apk] cache %d MB (shared); read from RAM %llu MB, from the card %llu MB (+%llu MB uncached); "
              "heap %u MB used, %u MB free; large-pool %u/%u MB (max free %u MB)\n",
              (int)(((uint64_t)g_nblk * BLK) >> 20), (unsigned long long)(g_hit >> 20),
              (unsigned long long)(g_miss >> 20), (unsigned long long)(g_direct >> 20),
              (unsigned)((uint32_t)mi.uordblks >> 20), (unsigned)((uint32_t)mi.fordblks >> 20),
              (unsigned)(lp_used >> 20), (unsigned)(lp_total >> 20), (unsigned)(lp_free >> 20));
}
