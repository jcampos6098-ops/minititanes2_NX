/* dcr_apkcache.c -- APK and OBB bytes kept in a shared RAM block cache.
 *
 * Overrides runtime/source/dcr_apkcache.c to:
 *   - cache the APK and every *.obb (e.g. main.198.com.turner.ttgfigures2.obb)
 *     in a single shared 64 KB LRU block pool capped by RT_APKCACHE_MAX_BLOCKS
 *     (4096 = 256 MB) and RT_APKCACHE_KEEP_FREE (384 MB) headroom in dlmalloc;
 *   - permanently pin the last 4 MB of each *.obb (covering the ZIP Central
 *     Directory + EOCD) in RAM so 12,000+ directory lookups do zero SD I/O;
 *   - avoid O(N) hash-table rebuilds or per-block mallinfo() walks;
 *   - expose slot open/stat/read/purge helpers for source/bionic_io.c and
 *     source/bionic_stdio.c so both open/read AND fopen/fread share the cache.
 * MIT. */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <switch.h>
#include <sys/types.h>

#include "dcr_apkcache.h"
#include "nx_init.h"
#include "port_config.h"
#include "tt2_mem.h"
#include "util.h"

#define BLK_SHIFT 16 /* 64 KB blocks */
#define BLK (1u << BLK_SHIFT)

#ifndef RT_APKCACHE_MAX_BLOCKS
#define RT_APKCACHE_MAX_BLOCKS 4096
#endif
#ifndef RT_APKCACHE_KEEP_FREE
#define RT_APKCACHE_KEEP_FREE (384u << 20)
#endif

#define MAX_BLOCKS RT_APKCACHE_MAX_BLOCKS
#define KEEP_FREE RT_APKCACHE_KEEP_FREE
#define HASH 8192u
#define NONE_IDX 0xFFFFu
#define TOMB_MARK 0xFFFFu
#define MAX_CACHE_FILES 8
#define OBB_TAIL_BYTES (4u << 20)

_Static_assert((HASH & (HASH - 1u)) == 0 && MAX_BLOCKS < HASH,
               "RT_APKCACHE_MAX_BLOCKS must stay below power-of-2 HASH");
_Static_assert(MAX_CACHE_FILES < 255, "slot index must fit in upper 8 bits of key");

typedef struct {
  uint32_t key; /* ((uint32_t)slot << 24) | blk_idx; ~0u = empty */
  uint32_t len;
  uint16_t prev, next; /* intrusive LRU doubly-linked list */
  uint8_t *data;
} Block;

typedef struct {
  char path[512];
  FsFile file;
  int state; /* 0 not tried, 1 ready, -1 unavailable */
  int is_obb;
  uint64_t size;
  time_t mtime;
  uint8_t *tail; /* pinned last OBB_TAIL_BYTES of *.obb */
  uint64_t tail_off;
  size_t tail_len;
} CacheFile;

static Block g_blk[MAX_BLOCKS];
static int g_nblk;
static uint16_t g_hash[HASH]; /* 0 empty, 0xFFFF tombstone, 1+idx occupied */
static uint32_t g_ntomb;
static uint16_t g_lru_head = NONE_IDX, g_lru_tail = NONE_IDX;
static CacheFile g_files[MAX_CACHE_FILES];
static int g_nfiles = 1; /* slot 0 reserved for the APK */
static Mutex g_mx;
static uint32_t g_alloc_checks;
static int g_allow_alloc = 1;
static uint64_t g_hit, g_miss, g_direct, g_tail_bytes;

static uint32_t fnv1a_lower(const char *s) {
  uint32_t h = 2166136261u;
  if (!s)
    return h;
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c >= 'A' && c <= 'Z')
      c = (unsigned char)(c - 'A' + 'a');
    h ^= c;
    h *= 16777619u;
  }
  return h;
}

static int ends_with_ci(const char *s, const char *suf) {
  size_t ls = strlen(s), lf = strlen(suf);
  return ls >= lf && strcasecmp(s + ls - lf, suf) == 0;
}

static time_t compute_mtime(const char *path, uint64_t size) {
  uint32_t h = fnv1a_lower(path) ^ (uint32_t)(size & 0xFFFFFFFFu);
  return (time_t)(1700000000u + (h & 0x00FFFFFFu));
}

void dcr_apkcache_set_path(const char *real) {
  mutexLock(&g_mx);
  snprintf(g_files[0].path, sizeof g_files[0].path, "%s", real ? real : "");
  mutexUnlock(&g_mx);
}

static int match_locked(const char *real, int create) {
  if (!real || !real[0])
    return -1;
  if (g_files[0].path[0] && strcasecmp(real, g_files[0].path) == 0)
    return 0;
  if (!ends_with_ci(real, ".obb"))
    return -1;
  for (int i = 1; i < g_nfiles; i++)
    if (strcasecmp(real, g_files[i].path) == 0)
      return i;
  if (create && g_nfiles < MAX_CACHE_FILES) {
    int slot = g_nfiles++;
    memset(&g_files[slot], 0, sizeof g_files[slot]);
    snprintf(g_files[slot].path, sizeof g_files[slot].path, "%s", real);
    g_files[slot].is_obb = 1;
    return slot;
  }
  return -1;
}

int dcr_apkcache_match(const char *real) {
  mutexLock(&g_mx);
  int r = match_locked(real, 0);
  mutexUnlock(&g_mx);
  return r;
}

int dcr_apkcache_is_apk(const char *real) { return dcr_apkcache_match(real) >= 0; }

static int open_slot_locked_ex(int slot, int quiet) {
  if (slot < 0 || slot >= MAX_CACHE_FILES)
    return 0;
  CacheFile *cf = &g_files[slot];
  if (cf->state)
    return cf->state > 0;
  if (!cf->path[0])
    return 0;
  cf->state = -1;
  FsFileSystem *fs = fsdevGetDeviceFileSystem("sdmc");
  const char *p = strncmp(cf->path, "sdmc:", 5) ? cf->path : cf->path + 5;
  s64 size = 0;
  Result rc = fs ? fsFsOpenFile(fs, p, FsOpenMode_Read, &cf->file)
                 : MAKERESULT(Module_Libnx, LibnxError_NotFound);
  if (R_FAILED(rc)) {
    if (!quiet)
      debugPrintf("[apk] %s is not cached (open 0x%x): read from card\n", cf->path, (unsigned)rc);
    return 0;
  }
  if (R_FAILED(fsFileGetSize(&cf->file, &size)) || size <= 0) {
    fsFileClose(&cf->file);
    return 0;
  }
  cf->size = (uint64_t)size;
  cf->mtime = compute_mtime(cf->path, cf->size);
  cf->state = 1;

  if (cf->is_obb) {
    size_t tlen = cf->size > OBB_TAIL_BYTES ? OBB_TAIL_BYTES : (size_t)cf->size;
    uint64_t toff = cf->size - tlen;
    uint8_t *tbuf = malloc(tlen);
    if (tbuf) {
      u64 got = 0;
      if (R_SUCCEEDED(fsFileRead(&cf->file, (s64)toff, tbuf, tlen, FsReadOption_None, &got)) &&
          got == tlen) {
        cf->tail = tbuf;
        cf->tail_off = toff;
        cf->tail_len = tlen;
        g_tail_bytes += tlen;
      } else {
        free(tbuf);
      }
    }
  }

  const char *base = strrchr(cf->path, '/');
  base = base ? base + 1 : cf->path;
  debugPrintf("[apk] slot %d (%s, %llu MB, tail %u MB) cached in shared pool (up to %u MB)\n", slot,
              base, (unsigned long long)(cf->size >> 20), (unsigned)(cf->tail_len >> 20),
              (unsigned)((MAX_BLOCKS * (uint64_t)BLK) >> 20));
  return 1;
}

static int open_slot_locked(int slot) { return open_slot_locked_ex(slot, 0); }

int dcr_apkcache_open_slot(const char *real) {
  mutexLock(&g_mx);
  int prev_n = g_nfiles;
  int slot = match_locked(real, 1);
  if (slot >= 0 && !open_slot_locked_ex(slot, slot >= prev_n)) {
    if (slot >= prev_n) {
      memset(&g_files[slot], 0, sizeof g_files[slot]);
      g_nfiles = prev_n;
    }
    slot = -1;
  }
  mutexUnlock(&g_mx);
  return slot;
}

uint64_t dcr_apkcache_slot_size(int slot) {
  mutexLock(&g_mx);
  uint64_t sz = (slot >= 0 && slot < MAX_CACHE_FILES && open_slot_locked(slot)) ? g_files[slot].size : 0;
  mutexUnlock(&g_mx);
  return sz;
}

time_t dcr_apkcache_slot_mtime(int slot) {
  mutexLock(&g_mx);
  time_t mt = (slot >= 0 && slot < MAX_CACHE_FILES && open_slot_locked(slot)) ? g_files[slot].mtime : 0;
  mutexUnlock(&g_mx);
  return mt;
}

const char *dcr_apkcache_slot_path(int slot) {
  return (slot >= 0 && slot < MAX_CACHE_FILES) ? g_files[slot].path : "";
}

static inline uint32_t hash_key(uint32_t key) { return (key * 2654435761u) & (HASH - 1u); }

static int ht_find(uint32_t key) {
  for (uint32_t h = hash_key(key), k = 0; k < HASH; k++, h = (h + 1u) & (HASH - 1u)) {
    uint16_t v = g_hash[h];
    if (v == 0)
      return -1;
    if (v == TOMB_MARK)
      continue;
    int idx = (int)(v - 1u);
    if (g_blk[idx].key == key)
      return idx;
  }
  return -1;
}

static void ht_rebuild(void) {
  memset(g_hash, 0, sizeof g_hash);
  g_ntomb = 0;
  for (int i = 0; i < g_nblk; i++) {
    uint32_t key = g_blk[i].key;
    if (key == ~0u)
      continue;
    for (uint32_t h = hash_key(key), k = 0; k < HASH; k++, h = (h + 1u) & (HASH - 1u)) {
      if (g_hash[h] == 0) {
        g_hash[h] = (uint16_t)(i + 1);
        break;
      }
    }
  }
}

static void ht_remove(uint32_t key) {
  if (key == ~0u)
    return;
  for (uint32_t h = hash_key(key), k = 0; k < HASH; k++, h = (h + 1u) & (HASH - 1u)) {
    uint16_t v = g_hash[h];
    if (v == 0)
      return;
    if (v != TOMB_MARK && g_blk[v - 1u].key == key) {
      g_hash[h] = TOMB_MARK;
      g_ntomb++;
      return;
    }
  }
}

static void ht_insert(uint32_t key, int idx) {
  if (g_ntomb > (HASH - MAX_BLOCKS) / 2u)
    ht_rebuild();
  uint32_t first_tomb = HASH;
  for (uint32_t h = hash_key(key), k = 0; k < HASH; k++, h = (h + 1u) & (HASH - 1u)) {
    uint16_t v = g_hash[h];
    if (v == 0) {
      uint32_t dst = first_tomb < HASH ? first_tomb : h;
      if (g_hash[dst] == TOMB_MARK && g_ntomb > 0)
        g_ntomb--;
      g_hash[dst] = (uint16_t)(idx + 1);
      return;
    }
    if (v == TOMB_MARK && first_tomb == HASH)
      first_tomb = h;
  }
}

static void lru_unlink(int i) {
  uint16_t p = g_blk[i].prev, n = g_blk[i].next;
  if (p != NONE_IDX)
    g_blk[p].next = n;
  else if (g_lru_head == (uint16_t)i)
    g_lru_head = n;
  if (n != NONE_IDX)
    g_blk[n].prev = p;
  else if (g_lru_tail == (uint16_t)i)
    g_lru_tail = p;
  g_blk[i].prev = g_blk[i].next = NONE_IDX;
}

static void lru_push_front(int i) {
  g_blk[i].prev = NONE_IDX;
  g_blk[i].next = g_lru_head;
  if (g_lru_head != NONE_IDX)
    g_blk[g_lru_head].prev = (uint16_t)i;
  g_lru_head = (uint16_t)i;
  if (g_lru_tail == NONE_IDX)
    g_lru_tail = (uint16_t)i;
}

static void lru_touch(int i) {
  if (g_lru_head == (uint16_t)i)
    return;
  lru_unlink(i);
  lru_push_front(i);
}

static int slot_for_new(void) {
  if (g_nblk < MAX_BLOCKS) {
    if ((g_alloc_checks++ & 31u) == 0u) {
      struct mallinfo mi = mallinfo();
      uint64_t heap = g_nxinit.heap ? g_nxinit.heap : (992ull << 20);
      g_allow_alloc = ((uint64_t)(uint32_t)mi.uordblks + BLK + KEEP_FREE <= heap);
    }
    if (g_allow_alloc) {
      uint8_t *d = malloc(BLK);
      if (d) {
        int i = g_nblk++;
        g_blk[i].data = d;
        g_blk[i].key = ~0u;
        g_blk[i].len = 0;
        g_blk[i].prev = g_blk[i].next = NONE_IDX;
        lru_push_front(i);
        return i;
      }
      g_allow_alloc = 0;
    }
  }
  if (g_lru_tail == NONE_IDX)
    return -1;
  return (int)g_lru_tail;
}

static Block *get_blk(int slot, uint32_t blk_idx) {
  uint32_t key = ((uint32_t)(slot & 0xFF) << 24) | (blk_idx & 0x00FFFFFFu);
  int i = ht_find(key);
  if (i >= 0) {
    lru_touch(i);
    return &g_blk[i];
  }
  i = slot_for_new();
  if (i < 0)
    return NULL;
  Block *b = &g_blk[i];
  if (b->key != ~0u) {
    ht_remove(b->key);
    b->key = ~0u;
  }
  CacheFile *cf = &g_files[slot];
  u64 got = 0;
  uint64_t off = (uint64_t)blk_idx << BLK_SHIFT;
  size_t want = off + BLK <= cf->size ? BLK : (size_t)(cf->size - off);
  if (R_FAILED(fsFileRead(&cf->file, (s64)off, b->data, want, FsReadOption_None, &got)) || got != want)
    return NULL;
  b->key = key;
  b->len = (uint32_t)want;
  ht_insert(key, i);
  lru_touch(i);
  return b;
}

long long dcr_apkcache_size(void) {
  mutexLock(&g_mx);
  long long r = open_slot_locked(0) ? (long long)g_files[0].size : -1;
  mutexUnlock(&g_mx);
  return r;
}

ssize_t dcr_apkcache_read_slot(int slot, uint64_t off, void *buf, size_t n) {
  if (!buf && n)
    return -1;
  mutexLock(&g_mx);
  if (!open_slot_locked(slot)) {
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
    if (cf->tail && pos >= cf->tail_off) {
      size_t avail = (size_t)(cf->tail_off + cf->tail_len - pos);
      size_t k = n - done;
      if (k > avail)
        k = avail;
      memcpy((char *)buf + done, cf->tail + (pos - cf->tail_off), k);
      g_hit += k;
      done += k;
      continue;
    }
    uint32_t blk_idx = (uint32_t)(pos >> BLK_SHIFT);
    uint32_t in = (uint32_t)(pos & (BLK - 1u));
    uint32_t key = ((uint32_t)(slot & 0xFF) << 24) | (blk_idx & 0x00FFFFFFu);
    int hit = ht_find(key) >= 0;
    Block *b = get_blk(slot, blk_idx);
    if (!b)
      break;
    size_t k = b->len > in ? b->len - in : 0;
    if (k > n - done)
      k = n - done;
    if (!k)
      break;
    memcpy((char *)buf + done, b->data + in, k);
    done += k;
    if (hit)
      g_hit += k;
    else
      g_miss += b->len;
  }
  if (done < n) {
    u64 got = 0;
    if (R_SUCCEEDED(fsFileRead(&cf->file, (s64)(off + done), (char *)buf + done, n - done,
                               FsReadOption_None, &got))) {
      g_direct += got;
      done += (size_t)got;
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
  size_t freed = 0;
  for (int i = 0; i < g_nblk; i++) {
    if (g_blk[i].data) {
      free(g_blk[i].data);
      freed += BLK;
    }
    g_blk[i].data = NULL;
    g_blk[i].key = ~0u;
    g_blk[i].prev = g_blk[i].next = NONE_IDX;
  }
  g_nblk = 0;
  g_ntomb = 0;
  g_lru_head = g_lru_tail = NONE_IDX;
  g_allow_alloc = 1;
  g_alloc_checks = 0;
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
  debugPrintf("[apk] cache %d MB (+%u MB pinned OBB tail); RAM %llu MB, card %llu MB (+%llu MB direct); "
              "heap %u MB used, %u MB free; large-pool %u/%u MB (max free %u MB)\n",
              (int)(((uint64_t)g_nblk * BLK) >> 20), (unsigned)(g_tail_bytes >> 20),
              (unsigned long long)(g_hit >> 20), (unsigned long long)(g_miss >> 20),
              (unsigned long long)(g_direct >> 20), (unsigned)((uint32_t)mi.uordblks >> 20),
              (unsigned)((uint32_t)mi.fordblks >> 20), (unsigned)(lp_used >> 20),
              (unsigned)(lp_total >> 20), (unsigned)(lp_free >> 20));
}
