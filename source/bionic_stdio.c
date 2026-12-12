/* bionic_stdio.c -- <stdio.h> for the bionic ABI (Mini Titanes 2 override).
 *
 * Overrides runtime/source/bionic_stdio.c to preserve FILE._file (+14) for
 * GCC libstdc++ (std::__basic_file<char>, which inlines fileno(fp) as
 * ldrsh r0, [fp, #14]):
 *   - b___sF[0..2] get _file = 0, 1, 2 at constructor time;
 *   - fake_fdopen(fd) sets f->_file = (short)fd (fake fds are 0x4000..0x403f);
 *   - /sys/ paths are forwarded to fake fds alongside /proc/ and /dev/;
 *   - read-only fopen of game.apk keeps a real newlib FILE* (real fd >= 0,
 *     still accelerated by bionic_io.c's apk_read on g_apk_fd[fd]);
 *   - stderr log lines bypass repeat suppression so crash errors are never hidden.
 * MIT.
 */
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <wchar.h>

#include "bionic.h"
#include "bionic_io.h"
#include "tt2_mem.h"
#include "dcr_path.h"
#include "rt_settings.h"
#include "util.h"

#ifndef RT_STDIO_READ_BUF
#define RT_STDIO_READ_BUF 0
#endif

#define APP_CACHE_DIR "/data/data/" PORT_PACKAGE "/cache"

_Static_assert(offsetof(FILE, _file) == 14, "newlib FILE._file must match bionic offset +14");

unsigned char b___sF[3 * B_FILE_SIZE];

__attribute__((constructor)) static void init_bionic_std_fds(void) {
  *(short *)(&b___sF[0] + 14) = 0;
  *(short *)(&b___sF[B_FILE_SIZE] + 14) = 1;
  *(short *)(&b___sF[2 * B_FILE_SIZE] + 14) = 2;
}

typedef enum { S_NONE, S_IN, S_OUT, S_ERR } StdKind;

static StdKind std_kind(const void *fp) {
  const unsigned char *p = fp;
  if (p == &b___sF[0]) return S_IN;
  if (p == &b___sF[B_FILE_SIZE]) return S_OUT;
  if (p == &b___sF[2 * B_FILE_SIZE]) return S_ERR;
  return S_NONE;
}

static FILE *real_fp(void *fp) {
  switch (std_kind(fp)) {
  case S_IN: return stdin;
  case S_OUT: return stdout;
  case S_ERR: return stderr;
  default: return (FILE *)fp;
  }
}

static Mutex g_rep_lock;
static char g_rep_line[256];
static StdKind g_rep_kind;
static unsigned g_rep_count;

static const char *stream_name(StdKind k) { return k == S_OUT ? "stdout" : "stderr"; }

static void rep_flush_locked(void) {
  if (g_rep_count)
    debugPrintf("[%s] (the line above %u more time%s)\n", stream_name(g_rep_kind), g_rep_count,
                g_rep_count > 1 ? "s" : "");
  g_rep_count = 0;
}

void dcr_stdio_flush_repeats(void) {
  mutexLock(&g_rep_lock);
  rep_flush_locked();
  g_rep_line[0] = 0;
  mutexUnlock(&g_rep_lock);
}

static void log_stream(StdKind k, const char *s, size_t n) {
  char line[1024];
  if (n >= sizeof line)
    n = sizeof line - 1;
  memcpy(line, s, n);
  line[n] = 0;
  mutexLock(&g_rep_lock);
  if (k != S_ERR && k == g_rep_kind && g_rep_line[0] && !strcmp(line, g_rep_line)) {
    g_rep_count++;
    mutexUnlock(&g_rep_lock);
    return;
  }
  rep_flush_locked();
  if (k != S_ERR && n < sizeof g_rep_line)
    memcpy(g_rep_line, line, n + 1);
  else
    g_rep_line[0] = 0;
  g_rep_kind = k;
  debugPrintf("[%s] %s%s", stream_name(k), line, (n && line[n - 1] == '\n') ? "" : "\n");
  mutexUnlock(&g_rep_lock);
}

/* -------------------------------------------------- fake-fd backed FILEs */
static int ck_read(void *c, char *buf, _READ_WRITE_BUFSIZE_TYPE n) { return (int)b_read((int)(intptr_t)c, buf, (size_t)n); }
static int ck_write(void *c, const char *buf, _READ_WRITE_BUFSIZE_TYPE n) { return (int)n; }
static fpos_t ck_seek(void *c, fpos_t off, int whence) { return (fpos_t)b_lseek64((int)(intptr_t)c, off, whence); }
static int ck_close(void *c) { return b_close((int)(intptr_t)c); }

static FILE *fake_fdopen(int fd) {
  FILE *f = funopen((void *)(intptr_t)fd, ck_read, ck_write, ck_seek, ck_close);
  if (f && fd >= 0 && fd <= 32767)
    f->_file = (short)fd;
  return f;
}

const char *dcr_addr_name(uint32_t a, char *buf, size_t cap); /* exc_handler.c */
int dcr_dircache_missing(const char *real);
void dcr_dircache_forget(void);

/* ----------------------------------------------------------- open/close */
void *b_fopen(const char *path, const char *mode) {
  if (!path || !mode) {
    b_set_errno(L_EINVAL);
    return NULL;
  }
  if (!strncmp(path, "/proc/", 6) || !strncmp(path, "/sys/", 5) || !strncmp(path, "/dev/", 5)) {
    int fd = b_open(path, L_O_RDONLY);
    return fd < 0 ? NULL : fake_fdopen(fd);
  }
  char buf[DCR_PATH_MAX];
  const char *real = dcr_translate_path(path, buf, sizeof buf);
  int writes = strpbrk(mode, "wa+") != NULL;
  if (!writes && dcr_dircache_missing(real)) { /* dcr_dircache.c */
    b_set_errno(L_ENOENT);
    return NULL;
  }
  if (!writes && dcr_apkcache_open_slot(real) >= 0) {
    int fd = b_open(path, L_O_RDONLY);
    if (fd >= 0) {
      FILE *cf = fake_fdopen(fd);
      if (!cf) {
        b_close(fd);
        b_set_errno(L_ENOMEM);
        return NULL;
      }
      setvbuf(cf, NULL, _IOFBF, 16384);
      if (dcr_path_traced(path))
        debugPrintf("[io] fopen(%s, %s) -> cache fd %d (%p)\n", path, mode, fd, (void *)cf);
      return cf;
    }
  }
  u64 t0 = armGetSystemTick();
  FILE *f = fopen(real, mode);
  if (f && writes)
    dcr_dircache_forget();
  u64 ms = armTicksToNs(armGetSystemTick() - t0) / 1000000ull;
  if (dcr_path_traced(path))
    debugPrintf("[io] fopen(%s, %s) -> %p\n", path, mode, (void *)f);
  static unsigned slow;
  if (ms >= 20 && slow < 200) {
    char who[64];
    slow++;
    debugPrintf("[io] slow fopen %llu ms: %s (%s) -> %s, from %s\n", (unsigned long long)ms, path,
                mode, f ? "ok" : "failed",
                dcr_addr_name((uint32_t)(uintptr_t)__builtin_return_address(0), who, sizeof who));
  }
  if (!f)
    b_fix_errno();
  else {
    b_track_open(fileno(f), real, writes);
#if RT_STDIO_READ_BUF
    if (!writes)
      setvbuf(f, NULL, _IOFBF, RT_STDIO_READ_BUF);
#endif
  }
  return f;
}

void *b_fdopen(int fd, const char *mode) {
  if (b_is_fake_fd(fd) || b_is_cache_fd(fd))
    return fake_fdopen(fd);
  FILE *f = fdopen(fd, mode);
  if (!f)
    b_fix_errno();
  return f;
}

int b_fclose(void *fp) {
  if (std_kind(fp) != S_NONE)
    return 0;
  int fd = fileno((FILE *)fp);
  if (fd >= 0 && !b_is_fake_fd(fd) && !b_is_cache_fd(fd))
    b_untrack_open(fd);
  return fclose((FILE *)fp);
}

/* --------------------------------------------------------------- output */
int b_vfprintf(void *fp, const char *fmt, va_list ap) {
  StdKind k = std_kind(fp);
  if (k == S_OUT || k == S_ERR) {
    char buf[1024];
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    if (n > 0)
      log_stream(k, buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
    return n;
  }
  return vfprintf(real_fp(fp), fmt, ap);
}

int b_fprintf(void *fp, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = b_vfprintf(fp, fmt, ap);
  va_end(ap);
  return r;
}

int b_vprintf(const char *fmt, va_list ap) { return b_vfprintf(&b___sF[B_FILE_SIZE], fmt, ap); }

int b_printf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = b_vprintf(fmt, ap);
  va_end(ap);
  return r;
}

int b_fputs(const char *s, void *fp) {
  StdKind k = std_kind(fp);
  if (k == S_OUT || k == S_ERR) {
    log_stream(k, s, strlen(s));
    return 1;
  }
  return fputs(s, real_fp(fp));
}

int b_puts(const char *s) {
  log_stream(S_OUT, s, strlen(s));
  return 1;
}

int b_fputc(int c, void *fp) {
  StdKind k = std_kind(fp);
  if (k == S_OUT || k == S_ERR)
    return (unsigned char)c;
  return fputc(c, real_fp(fp));
}
int b_putc(int c, void *fp) { return b_fputc(c, fp); }
int b_putchar(int c) { return (unsigned char)c; }

size_t b_fwrite(const void *p, size_t sz, size_t n, void *fp) {
  StdKind k = std_kind(fp);
  if (k == S_OUT || k == S_ERR) {
    log_stream(k, p, sz * n);
    return n;
  }
  return fwrite(p, sz, n, real_fp(fp));
}

int b_fflush(void *fp) {
  if (!fp || std_kind(fp) != S_NONE)
    return 0;
  return fflush((FILE *)fp);
}

/* ---------------------------------------------------------------- input */
size_t b_fread(void *p, size_t sz, size_t n, void *fp) {
  if (std_kind(fp) != S_NONE)
    return 0;
  return fread(p, sz, n, (FILE *)fp);
}

char *b_fgets(char *s, int n, void *fp) {
  if (std_kind(fp) != S_NONE)
    return NULL;
  return fgets(s, n, (FILE *)fp);
}

int b_getc(void *fp) { return std_kind(fp) != S_NONE ? EOF : getc((FILE *)fp); }
int b_ungetc(int c, void *fp) { return std_kind(fp) != S_NONE ? EOF : ungetc(c, (FILE *)fp); }

int b_fscanf(void *fp, const char *fmt, ...) {
  if (std_kind(fp) != S_NONE)
    return EOF;
  va_list ap;
  va_start(ap, fmt);
  int r = vfscanf((FILE *)fp, fmt, ap);
  va_end(ap);
  return r;
}

/* ---------------------------------------------------------- positioning */
int b_fseek(void *fp, long off, int whence) {
  if (std_kind(fp) != S_NONE) {
    b_set_errno(L_ESPIPE);
    return -1;
  }
  int r = fseek((FILE *)fp, off, whence);
  if (r)
    b_fix_errno();
  return r;
}

long b_ftell(void *fp) { return std_kind(fp) != S_NONE ? -1 : ftell((FILE *)fp); }
void b_clearerr(void *fp) { if (std_kind(fp) == S_NONE) clearerr((FILE *)fp); }

/* ----------------------------------------------------------- wide chars */
wint_t b_getwc(void *fp) { return std_kind(fp) != S_NONE ? WEOF : getwc((FILE *)fp); }
wint_t b_putwc(wchar_t c, void *fp) { return std_kind(fp) != S_NONE ? (wint_t)c : putwc(c, (FILE *)fp); }
wint_t b_ungetwc(wint_t c, void *fp) { return std_kind(fp) != S_NONE ? WEOF : ungetwc(c, (FILE *)fp); }

int b_feof(void *fp) { return std_kind(fp) != S_NONE ? 0 : feof((FILE *)fp); }
int b_fgetc(void *fp) { return std_kind(fp) != S_NONE ? EOF : fgetc((FILE *)fp); }
wchar_t *b_fgetws(wchar_t *s, int n, void *fp) {
  return std_kind(fp) != S_NONE ? NULL : fgetws(s, n, (FILE *)fp);
}
void b_setbuf(void *fp, char *buf) {
  if (std_kind(fp) == S_NONE)
    setvbuf((FILE *)fp, buf, buf ? _IOFBF : _IONBF, BUFSIZ);
}
int b_fseeko(void *fp, b_off_t off, int whence) {
  if (std_kind(fp) != S_NONE)
    return -1;
  int r = fseeko((FILE *)fp, (off_t)off, whence);
  if (r)
    b_fix_errno();
  return r;
}
b_off_t b_ftello(void *fp) {
  if (std_kind(fp) != S_NONE)
    return -1;
  off_t r = ftello((FILE *)fp);
  if (r > 0x7fffffff) {
    b_set_errno(L_EOVERFLOW);
    return -1;
  }
  return (b_off_t)r;
}

int b_setvbuf(void *fp, char *buf, int mode, size_t size) {
  if (std_kind(fp) != S_NONE)
    return 0;
  return setvbuf((FILE *)fp, buf, mode, size);
}

void *b_popen(const char *cmd, const char *mode) {
  debugPrintf("[stdio] popen(\"%s\") refused\n", cmd ? cmd : "");
  b_set_errno(L_ENOSYS);
  return NULL;
}
int b_pclose(void *fp) {
  b_set_errno(L_ECHILD);
  return -1;
}

/* ---------------------------------------------------------------- extras */
int b_ferror(void *fp) { return std_kind(fp) != S_NONE ? 0 : ferror((FILE *)fp); }

void *b_freopen(const char *path, const char *mode, void *fp) {
  if (std_kind(fp) != S_NONE)
    return fp;
  if (!path || !mode) {
    b_set_errno(L_EINVAL);
    return NULL;
  }
  char buf[DCR_PATH_MAX];
  const char *real = dcr_translate_path(path, buf, sizeof buf);
  int fd = fileno((FILE *)fp);
  if (fd >= 0)
    b_untrack_open(fd);
  FILE *f = freopen(real, mode, (FILE *)fp);
  if (!f)
    b_fix_errno();
  else
    b_track_open(fileno(f), real, strpbrk(mode, "wa+") != NULL);
  return f;
}

static volatile uint32_t g_tmp_seq;

void *b_tmpfile(void) {
  char path[128];
  snprintf(path, sizeof path, APP_CACHE_DIR "/tmp%08lx.tmp",
           (unsigned long)__atomic_add_fetch(&g_tmp_seq, 1, __ATOMIC_RELAXED));
  return b_fopen(path, "w+b");
}

char *b_tmpnam(char *buf) {
  static char own[128];
  char *out = buf ? buf : own;
  snprintf(out, sizeof own, APP_CACHE_DIR "/tmp%08lx",
           (unsigned long)__atomic_add_fetch(&g_tmp_seq, 1, __ATOMIC_RELAXED));
  return out;
}

int b___srget(void *fp) {
  if (std_kind(fp) != S_NONE)
    return EOF;
  return __srget_r(_REENT, (FILE *)fp);
}
