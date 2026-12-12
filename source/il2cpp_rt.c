/* il2cpp_rt.c -- what IL2CPP's garbage collector needs from the OS, and does
 * not get from Horizon.
 *
 * STOP-THE-WORLD. libil2cpp's Boehm collector stops every other thread with
 * tgkill(pid, tid, SIG_SUSPEND) and restarts them with SIG_THR_RESTART; each
 * thread's signal handler records where its stack is, acknowledges on
 * GC_suspend_ack_sem and sleeps in sigsuspend until the world restarts. Horizon
 * has no signals, so the handler's work is done FOR the thread, from the
 * collector, as the handler in this libil2cpp does it (libil2cpp+0x1049d94):
 *
 *   suspend:  find the thread's GC_Thread in GC_threads[id & 0xff]; if its
 *             last_stop_count is GC_stop_count, stop (a retry for a thread
 *             already stopped). Otherwise pause the thread
 *             (svcSetThreadActivity), read its registers, push r0-r12 and lr
 *             below its sp so the conservative scan sees them, publish that as
 *             stack_ptr, post the semaphore, set last_stop_count.
 *   restart:  resume the thread. This collector waits for no acknowledgement.
 *
 * Nothing in this path may log or allocate: another thread may be paused while
 * holding the log's or the allocator's lock. Counters are reported later, from
 * the main loop.
 *
 * The addresses are for Mini Titanes 2 1.1.10's libil2cpp (Unity 2018.4.27f1). The
 * handler's first words are checked before any of them is used. MIT.
 */
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "bionic_pthread.h"
#include "config.h"
#include "dcr_patches.h"
#include "imports.h"
#include "so_util.h"
#include "su_video.h"
#include "util.h"

extern so_module il2cpp_mod;

#if DCR_PATCH_IL2CPP_GC
/* Mini Titanes 2 (Unity 2018.4.27f1, libil2cpp.so BuildID f79c9d612a89a6e7e35f01818da043f166810f36) */
#define RVA_SUSPEND_HANDLER 0x00490da4u
static const uint32_t k_guard_handler[4] = {0xe92d4df0u, 0xe28db018u, 0xe24dd008u, 0xebfb2c05u};
#define RVA_STOP_COUNT      0x0283ace0u
#define RVA_RETRY_SIGNALS   0x0283ace8u
#define RVA_SIG_SUSPEND     0x02750bf8u
#define RVA_SIG_RESTART     0x02750bfcu
#define RVA_GC_THREADS      0x0283acf4u
#define RVA_ACK_SEM         0x028e7598u

/* GC_Thread (Unity 2018.4 Boehm GC: no tid field; bit 0 of last_stop_count is restarted flag) */
typedef struct GcThread {
  struct GcThread *next;             /* +0x00 */
  uintptr_t id;                      /* +0x04 (pthread_t) */
  volatile uint32_t last_stop_count; /* +0x08 */
  void *volatile stack_ptr;          /* +0x0c */
} GcThread;

typedef int (*fn_sem_post)(void *sem);

static fn_sem_post g_sem_post;
static volatile uint32_t *g_stop_count;
static volatile int *g_retry_signals;
static volatile int *g_sig_suspend, *g_sig_restart;
static GcThread **g_threads;
static void *g_ack_sem;
static int g_gc_ready;

static volatile uint32_t g_n_suspend, g_n_restart, g_n_retry, g_n_ctx_fail, g_n_unknown;
uint32_t dcr_gc_suspends(void) { return g_n_suspend; }

/* svcGetThreadContext3 with the kernel's own 0x320-byte ThreadContext. For an
 * AArch32 thread the kernel fills r[0..14] (sp = r[13], lr = r[14]). */
typedef struct {
  uint64_t r[29];
  uint64_t fp, lr, sp, pc;
  uint32_t psr, _pad;
  uint8_t v[32][16];
  uint32_t fpcr, fpsr;
  uint64_t tpidr;
} KThreadContext;
_Static_assert(sizeof(KThreadContext) == 0x320, "kernel ThreadContext is 0x320 bytes");

static Result get_thread_context(KThreadContext *ctx, Handle h) {
  register uint32_t r0 __asm__("r0") = (uint32_t)(uintptr_t)ctx;
  register uint32_t r1 __asm__("r1") = h;
  /* The 32-bit SVC ABI returns with r1-r3 zeroed: they must be clobbers. */
  __asm__ volatile("svc 0x33" : "+r"(r0), "+r"(r1) : : "r2", "r3", "r12", "lr", "memory");
  return r0;
}

int dcr_il2cpp_install(void) {
  const uintptr_t b = (uintptr_t)il2cpp_mod.load_virtbase;
  if (dcr_guard_ok(&il2cpp_mod, RVA_SUSPEND_HANDLER, k_guard_handler, "GC suspend handler")) {
    g_stop_count = (volatile uint32_t *)(b + RVA_STOP_COUNT);
    g_retry_signals = (volatile int *)(b + RVA_RETRY_SIGNALS);
    g_sig_suspend = (volatile int *)(b + RVA_SIG_SUSPEND);
    g_sig_restart = (volatile int *)(b + RVA_SIG_RESTART);
    g_threads = (GcThread **)(b + RVA_GC_THREADS);
    g_ack_sem = (void *)(b + RVA_ACK_SEM);
    g_sem_post = (fn_sem_post)dcr_import_lookup("sem_post");
    g_gc_ready = g_sem_post != NULL;
  }
  debugPrintf("[il2cpp] GC bridge %s\n", g_gc_ready ? "armed" : "NOT ARMED -- the first collection will hang");
  return g_gc_ready;
}

static GcThread *gc_lookup(const BThread *t) {
  const uintptr_t id = (uintptr_t)t;
  const unsigned idx = (unsigned)(((id >> 16) ^ (id >> 8) ^ id) & 0xffu);
  GcThread *me = g_threads[idx];
  while (me && me->id != id)
    me = me->next;
  return me;
}

static int in_stack(const BThread *t, uintptr_t p) {
  uintptr_t lo = (uintptr_t)t->stack_base;
  return lo && p >= lo && p <= lo + t->stack_size;
}

static void gc_suspend(BThread *t) {
  GcThread *me = gc_lookup(t);
  if (!me) {
    g_n_unknown++;
    return; /* not a GC thread: the collector does not wait for it */
  }
  const uint32_t stop = *g_stop_count;
  if ((me->last_stop_count & ~1u) == stop) {
    g_n_retry++;
    return;
  }
  KThreadContext ctx;
  uintptr_t sp = 0;
  b_pause_lock();
  svcSetThreadActivity(t->handle, ThreadActivity_Paused);
  t->gc_paused = 1;
  if (R_SUCCEEDED(get_thread_context(&ctx, t->handle)))
    sp = (uintptr_t)ctx.r[13];
  b_pause_unlock();
  if (!in_stack(t, sp)) {
    /* Unknown sp: scan the whole stack. Conservative, never unsafe. */
    g_n_ctx_fail++;
    me->stack_ptr = t->stack_base;
  } else {
    uint32_t *save = (uint32_t *)((sp - 16 * 4) & ~7u);
    for (int i = 0; i < 13; i++)
      save[i] = (uint32_t)ctx.r[i];
    save[13] = (uint32_t)ctx.r[14];
    me->stack_ptr = save;
  }
  me->last_stop_count = stop;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  g_n_suspend++;
  g_sem_post(g_ack_sem);
}

static void gc_restart(BThread *t) {
  const int ack = g_retry_signals && *g_retry_signals;
  b_pause_lock();
  if (ack) {
    GcThread *me = gc_lookup(t);
    if (me) {
      me->last_stop_count = (*g_stop_count) | 1u;
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }
  }
  if (t->gc_paused) {
    t->gc_paused = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    svcSetThreadActivity(t->handle, ThreadActivity_Runnable);
  }
  b_pause_unlock();
  if (ack)
    g_sem_post(g_ack_sem);
  g_n_restart++;
}

/* Called by bionic_signal.c for every tkill/pthread_kill. */
int port_gc_signal(BThread *t, int sig) {
  if (!g_gc_ready || !t || sig <= 0)
    return 0;
  if (sig == *g_sig_suspend) {
    gc_suspend(t);
    return 1;
  }
  if (sig == *g_sig_restart) {
    gc_restart(t);
    return 1;
  }
  return 0;
}

void dcr_il2cpp_report(void) {
  if (!g_n_suspend && !g_n_unknown)
    return;
  debugPrintf("[il2cpp] GC bridge: %lu suspends, %lu restarts, %lu retries, %lu full-stack scans, %lu non-GC threads\n",
              (unsigned long)g_n_suspend, (unsigned long)g_n_restart, (unsigned long)g_n_retry,
              (unsigned long)g_n_ctx_fail, (unsigned long)g_n_unknown);
}
#else
uint32_t dcr_gc_suspends(void) { return 0; }

int dcr_il2cpp_install(void) {
  debugPrintf("[il2cpp] GC bridge disabled (TT1 libil2cpp RVAs)\n");
  return 0;
}

int port_gc_signal(BThread *t, int sig) {
  (void)t, (void)sig;
  return 0;
}

void dcr_il2cpp_report(void) {}
#endif

int b_tkill(int tid, int sig);
int b_tgkill(int pid, int tid, int sig) {
  (void)pid;
  return b_tkill(tid, sig);
}

/* ---------------------------------------------------------- VideoPlayer
 * The intro (NewGameIntroController / TitleScreenController / InitController)
 * uses UnityEngine.Video.VideoPlayer on a URL. Its Android backend needs
 * MediaExtractor and MediaCodec, which are not here: the game would wait on a
 * player that never starts. So the managed entry points the game uses are
 * replaced: set_url notes the file, Play starts non-blocking background
 * decoding in su_video.c while Unity keeps rendering subtitles and the Skip
 * button, Stop stops it without raising loopPointReached, get_isPlaying
 * tracks playback state, and dcr_il2cpp_video_done() raises
 * loopPointReached on natural completion. */
#if DCR_PATCH_IL2CPP_VIDEO
#define RVA_VP_SET_URL    0x0208932cu /* UnityEngine.Video.VideoPlayer::set_url */
#define RVA_VP_PLAY       0x020893d4u /* UnityEngine.Video.VideoPlayer::Play */
#define RVA_VP_STOP       0x02089464u /* UnityEngine.Video.VideoPlayer::Stop */
#define RVA_VP_IS_PLAYING 0x020894f4u /* UnityEngine.Video.VideoPlayer::get_isPlaying */
#define RVA_VP_LOOP_POINT 0x0208a854u /* VideoPlayer::InvokeLoopPointReachedCallback_Internal */
static const uint32_t k_guard_set_url[4]    = {0xe92d4c70u, 0xe28db010u, 0xe1a05000u, 0xe59f0054u};
static const uint32_t k_guard_play[4]       = {0xe92d4830u, 0xe28db008u, 0xe1a04000u, 0xe59f004cu};
static const uint32_t k_guard_stop[4]       = {0xe92d4830u, 0xe28db008u, 0xe1a04000u, 0xe59f004cu};
static const uint32_t k_guard_is_playing[4] = {0xe92d4830u, 0xe28db008u, 0xe1a04000u, 0xe59f004cu};

typedef struct {
  void *klass, *monitor;
  int32_t length;
  uint16_t chars[];
} Il2CppStr;

static char g_vp_url[256];
static void *g_vp;

static void vp_set_url(void *self, const Il2CppStr *url, void *method) {
  (void)self, (void)method;
  size_t n = 0;
  for (int i = 0; url && i < url->length && n + 1 < sizeof g_vp_url; i++)
    g_vp_url[n++] = (char)url->chars[i];
  g_vp_url[n] = 0;
  debugPrintf("[video] VideoPlayer url %s\n", g_vp_url);
}

static void vp_play(void *self, void *method) {
  (void)method;
  const char *slash = strrchr(g_vp_url, '/');
  const char *name = slash ? slash + 1 : g_vp_url;
  if (!name[0])
    return;
  char path[300];
  snprintf(path, sizeof path, "Videos/%s", name);
  g_vp = self;
  su_vp_start(path);
}

static void vp_stop(void *self, void *method) {
  (void)method;
  if (g_vp == self || !self)
    g_vp = NULL;
  su_vp_stop();
}

static uint8_t vp_is_playing(void *self, void *method) {
  (void)self, (void)method;
  return (uint8_t)(su_vp_is_playing() ? 1 : 0);
}

void dcr_il2cpp_video_done(void) {
  if (!g_vp)
    return;
  void *vp = g_vp;
  g_vp = NULL;
  /* Unity 2018.4 static InvokeLoopPointReachedCallback_Internal(VideoPlayer source) passes source in r0. */
  void (*invoke)(void *, void *) =
      (void (*)(void *, void *))((uintptr_t)il2cpp_mod.load_virtbase + RVA_VP_LOOP_POINT);
  invoke(vp, NULL);
}

void dcr_il2cpp_video_install(void) {
  const int a = dcr_hook(&il2cpp_mod, RVA_VP_SET_URL, k_guard_set_url, (void *)vp_set_url, "VideoPlayer.set_url");
  const int b = dcr_hook(&il2cpp_mod, RVA_VP_PLAY, k_guard_play, (void *)vp_play, "VideoPlayer.Play");
  const int c = dcr_hook(&il2cpp_mod, RVA_VP_STOP, k_guard_stop, (void *)vp_stop, "VideoPlayer.Stop");
  const int d = dcr_hook(&il2cpp_mod, RVA_VP_IS_PLAYING, k_guard_is_playing, (void *)vp_is_playing,
                         "VideoPlayer.get_isPlaying");
  debugPrintf("[il2cpp] VideoPlayer %s\n", (a && b && c && d) ? "non-blocking player armed" : "NOT fully replaced");
}
#else
void dcr_il2cpp_video_done(void) {}

void dcr_il2cpp_video_install(void) {
  debugPrintf("[il2cpp] VideoPlayer hook disabled (TT1 libil2cpp RVAs)\n");
}
#endif

/* ---------------------------------------------------------- Shop font fix
 * In Spanish/localized builds, LocalizedText::Start() -> UpdateFont() swaps
 * FigureNameTextMP on active ShopToyBox front panels from baveuse SDF1 (512x512
 * atlas) to FREDFREDBURGERHEADLINE-BLACK SDF (1024x1024 atlas), while hidden
 * back boxes keep baveuse SDF1 until revealed. ShopController::AddSharedFontMaterial
 * matches cached fonts only by faceColor/outlineColor and overwrites front boxes'
 * fontSharedMaterial with a mismatched font atlas, slicing figure names into
 * garbled blocks. Color each text component's own font material instead. */
#if DCR_PATCH_IL2CPP_SHOP_FONT
#define RVA_SHOP_ADD_SHARED_FONT  0x020d5bccu /* ShopController::AddSharedFontMaterial */
#define RVA_TMP_SET_FACE_COLOR    0x00a214a8u /* TMPro.TMP_Text::set_faceColor */
#define RVA_TMP_SET_OUTLINE_COLOR 0x00a21644u /* TMPro.TMP_Text::set_outlineColor */
#define OFF_TMP_FACE_COLOR        0x154u      /* TMP_Text::m_faceColor */
#define OFF_TMP_OUTLINE_COLOR     0x158u      /* TMP_Text::m_outlineColor */

static const uint32_t k_guard_shop_add_font[4]  = {0xe92d4ff0u, 0xe28db01cu, 0xe24dd00cu, 0xe1a05000u};
static const uint32_t k_guard_tmp_set_face[4]   = {0xe92d4830u, 0xe28db008u, 0xe1a04000u, 0xe3a02000u};
static const uint32_t k_guard_tmp_set_outline[4] = {0xe92d4830u, 0xe28db008u, 0xe1a04000u, 0xe3a02000u};

typedef void (*fn_tmp_set_color)(void *text, uint32_t color, void *method);
static fn_tmp_set_color g_tmp_set_face;
static fn_tmp_set_color g_tmp_set_outline;

static void tt2_shop_add_shared_font_material(void *self, void *text, uint32_t face_color,
                                              uint32_t outline_color, void *method) {
  (void)self, (void)method;
  if (!text)
    return;
  /* Force TMP_Text::set_faceColor / set_outlineColor to push colors onto the
   * box's current (localized) font material even after DelayRecheckFontMaterial. */
  *(uint32_t *)((uintptr_t)text + OFF_TMP_FACE_COLOR) = ~face_color;
  *(uint32_t *)((uintptr_t)text + OFF_TMP_OUTLINE_COLOR) = ~outline_color;
  g_tmp_set_face(text, face_color, NULL);
  g_tmp_set_outline(text, outline_color, NULL);
}

void dcr_il2cpp_shop_font_install(void) {
  const uintptr_t b = (uintptr_t)il2cpp_mod.load_virtbase;
  int ok = 0;
  if (dcr_guard_ok(&il2cpp_mod, RVA_TMP_SET_FACE_COLOR, k_guard_tmp_set_face, "TMP_Text.set_faceColor") &&
      dcr_guard_ok(&il2cpp_mod, RVA_TMP_SET_OUTLINE_COLOR, k_guard_tmp_set_outline, "TMP_Text.set_outlineColor")) {
    const uint32_t *f_words = (const uint32_t *)(b + RVA_TMP_SET_FACE_COLOR);
    const uint32_t *o_words = (const uint32_t *)(b + RVA_TMP_SET_OUTLINE_COLOR);
    if (f_words[4] == 0xe5940154u && o_words[4] == 0xe5940158u) {
      g_tmp_set_face = (fn_tmp_set_color)(b + RVA_TMP_SET_FACE_COLOR);
      g_tmp_set_outline = (fn_tmp_set_color)(b + RVA_TMP_SET_OUTLINE_COLOR);
      ok = dcr_hook(&il2cpp_mod, RVA_SHOP_ADD_SHARED_FONT, k_guard_shop_add_font,
                    (void *)tt2_shop_add_shared_font_material, "ShopController.AddSharedFontMaterial");
    } else {
      debugPrintf("[il2cpp] TMP_Text field-offset guard mismatch (0x%08lx, 0x%08lx)\n",
                  (unsigned long)f_words[4], (unsigned long)o_words[4]);
    }
  }
  debugPrintf("[il2cpp] ShopController.AddSharedFontMaterial: per-box font material fix %s\n",
              ok ? "armed" : "NOT armed");
}
#else
void dcr_il2cpp_shop_font_install(void) {}
#endif

/* dcr_prof.c's names for managed frames came from Mono's tables, and its
 * stop-the-world total from the Mono bridge. */
int dcr_mono_method_name(uint32_t addr, char *buf, size_t cap) {
  (void)addr, (void)buf, (void)cap;
  return 0;
}

uint64_t dcr_gc_stopped_ns(void) { return 0; }
