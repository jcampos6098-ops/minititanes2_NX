/* util.c -- debug log + small helpers (Mini Titanes 2 override).
 *
 * Overrides runtime/source/util.c to:
 *   - fsync debug.log on every line during boot (!g_quiet) so stdout/stderr
 *     and Unity logs right before a crash are never lost on the SD card;
 *   - maintain an 8 KB tail ring (g_tail) updated on every debugPrintf() call
 *     so crash.log always captures the final boot/stderr lines too.
 * MIT.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>
#include <unistd.h>

#include "rt_settings.h"
#include "util.h"

#ifndef RT_LOG_FSYNC
#define RT_LOG_FSYNC 1
#endif

static Mutex g_log_lock;
static FILE *g_log_fp;
static int g_quiet;
static int g_console;
static int g_console_text;
static int g_console_retired;
static rt_progress_fn g_progress_fn;

uint32_t log_lock_word(void) { return __atomic_load_n((uint32_t *)&g_log_lock, __ATOMIC_RELAXED); }

#define RING_SIZE (256 * 1024)
static char g_ring[RING_SIZE];
static size_t g_ring_head;
static size_t g_ring_flushed;

#define TAIL_SIZE 8192
static char g_tail[TAIL_SIZE];
static size_t g_tail_head;

static void sync_file(void) {
  if (g_log_fp) {
    fflush(g_log_fp);
    if (RT_LOG_FSYNC)
      fsync(fileno(g_log_fp));
  }
}

void log_init(const char *root) {
  char path[512], prev[512];
  snprintf(path, sizeof path, "%s/debug.log", root);
  snprintf(prev, sizeof prev, "%s/debug.prev.log", root);
  mutexLock(&g_log_lock);
  if (!g_log_fp) {
    remove(prev);
    rename(path, prev);
    g_log_fp = fopen(path, "w");
  }
  mutexUnlock(&g_log_lock);
}

void log_set_quiet(int quiet) {
  if (!quiet)
    log_flush_ring();
  mutexLock(&g_log_lock);
  if (quiet)
    sync_file();
  g_quiet = quiet;
  mutexUnlock(&g_log_lock);
}

static void ring_put(const char *s, size_t n) {
  for (size_t i = 0; i < n; i++)
    g_ring[(g_ring_head + i) % RING_SIZE] = s[i];
  g_ring_head += n;
}

static void tail_put(const char *s, size_t n) {
  for (size_t i = 0; i < n; i++)
    g_tail[(g_tail_head + i) % TAIL_SIZE] = s[i];
  g_tail_head += n;
}

/* Lock-free: called by exc_handler.c with the world stopped. */
size_t log_ring_tail(char *dst, size_t cap) {
  if (!cap)
    return 0;
  if (g_ring_head > g_ring_flushed) {
    size_t have = g_ring_head - g_ring_flushed;
    if (have > RING_SIZE)
      have = RING_SIZE;
    if (have > cap - 1)
      have = cap - 1;
    size_t start = g_ring_head - have;
    for (size_t i = 0; i < have; i++)
      dst[i] = g_ring[(start + i) % RING_SIZE];
    dst[have] = 0;
    return have;
  }
  size_t head = g_tail_head;
  if (!head)
    return 0;
  size_t have = head < TAIL_SIZE ? head : TAIL_SIZE;
  if (have > cap - 1)
    have = cap - 1;
  size_t start = head - have;
  for (size_t i = 0; i < have; i++)
    dst[i] = g_tail[(start + i) % TAIL_SIZE];
  dst[have] = 0;
  return have;
}

void log_flush_ring(void) {
  mutexLock(&g_log_lock);
  if (g_log_fp && g_ring_head > g_ring_flushed) {
    size_t lost = 0;
    if (g_ring_head - g_ring_flushed > RING_SIZE) {
      lost = g_ring_head - g_ring_flushed - RING_SIZE;
      g_ring_flushed = g_ring_head - RING_SIZE;
    }
    if (lost)
      fprintf(g_log_fp, "[log] %u bytes dropped from the RAM ring\n", (unsigned)lost);
    while (g_ring_flushed < g_ring_head) {
      size_t off = g_ring_flushed % RING_SIZE;
      size_t n = g_ring_head - g_ring_flushed;
      if (n > RING_SIZE - off)
        n = RING_SIZE - off;
      fwrite(g_ring + off, 1, n, g_log_fp);
      g_ring_flushed += n;
    }
    sync_file();
  }
  mutexUnlock(&g_log_lock);
}

void (*dcr_log_tap)(const char *line);

void debugPrintf(const char *fmt, ...) {
  char buf[1536];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (n < 0)
    return;
  if ((size_t)n >= sizeof buf)
    n = sizeof buf - 1;
  if (dcr_log_tap)
    dcr_log_tap(buf);

  mutexLock(&g_log_lock);
  size_t sn = (size_t)n;
  while (sn && (buf[sn - 1] == '\n' || buf[sn - 1] == '\r'))
    sn--;
  svcOutputDebugString(buf, sn);
  tail_put(buf, (size_t)n);
  if (g_quiet) {
    ring_put(buf, (size_t)n);
  } else if (g_log_fp) {
    fwrite(buf, 1, (size_t)n, g_log_fp);
    fflush(g_log_fp);
  }
  if (g_console && g_console_text) {
    fwrite(buf, 1, (size_t)n, stdout);
    if (!g_quiet)
      consoleUpdate(NULL);
  }
  mutexUnlock(&g_log_lock);
}

void log_console_open(void) {
  if (!nwindowIsValid(nwindowGetDefault()))
    return;
  mutexLock(&g_log_lock);
  if (!g_console && !g_console_retired) {
    consoleInit(NULL);
    g_console = 1;
    consoleUpdate(NULL);
  }
  mutexUnlock(&g_log_lock);
}

void log_console_show_text(void) {
  mutexLock(&g_log_lock);
  if (g_console && !g_console_text) {
    g_console_text = 1;
    printf("%s for Switch\n\n", PORT_TITLE);
    consoleUpdate(NULL);
  }
  mutexUnlock(&g_log_lock);
}

int log_console_active(void) { return g_console; }

void log_progress_set_renderer(rt_progress_fn fn) {
  mutexLock(&g_log_lock);
  g_progress_fn = fn;
  mutexUnlock(&g_log_lock);
}

static int centre(int cols, int n) { return n < cols ? (cols - n) / 2 + 1 : 1; }

void log_console_progress(const char *what, int permille) {
  static char last[96];
  static int last_pct = -1, last_where;
  if (!what)
    what = "";
  if (permille < 0)
    permille = 0;
  if (permille > 1000)
    permille = 1000;
  const int pct = permille / 10;
  rt_progress_fn fn = NULL;
  mutexLock(&g_log_lock);
  const int where = g_console ? (g_console_text ? 0 : 1) : (g_progress_fn ? 2 : 0);
  if (where && (pct != last_pct || where != last_where || strncmp(what, last, sizeof last - 1))) {
    last_pct = pct;
    last_where = where;
    snprintf(last, sizeof last, "%s", what);
    if (where == 2) {
      fn = g_progress_fn;
    } else {
      enum { COLS = 80, BAR = 56 };
      const int fill = permille * BAR / 1000;
      char bar[BAR + 1];
      for (int i = 0; i < BAR; i++)
        bar[i] = i < fill ? '#' : '-';
      bar[BAR] = 0;
      static const char title[] = PORT_TITLE, note[] = PORT_SETUP_NOTE;
      printf("\x1b[2J");
      printf("\x1b[18;%dH\x1b[32;1m%s\x1b[0m", centre(COLS, (int)strlen(title)), title);
      printf("\x1b[20;%dH%s", centre(COLS, (int)strlen(note)), note);
      printf("\x1b[23;%dH[\x1b[32m%s\x1b[0m] %3d%%", (COLS - BAR - 7) / 2 + 1, bar, pct);
      printf("\x1b[25;%dH%s", centre(COLS, (int)strlen(last)), last);
      fflush(stdout);
      consoleUpdate(NULL);
    }
  }
  mutexUnlock(&g_log_lock);
  if (fn)
    fn(PORT_TITLE, PORT_SETUP_NOTE, what, permille);
}

void log_console_close(void) {
  mutexLock(&g_log_lock);
  if (g_console) {
    consoleExit(NULL);
    g_console = 0;
  }
  g_console_retired = 1;
  mutexUnlock(&g_log_lock);
}

void log_console_update(void) {
  mutexLock(&g_log_lock);
  if (g_console && g_console_text)
    consoleUpdate(NULL);
  mutexUnlock(&g_log_lock);
}

extern volatile uint32_t __dcr_reloc_path __attribute__((visibility("hidden")));
int dcr_is_emulator(void) { return __dcr_reloc_path == 2; }
