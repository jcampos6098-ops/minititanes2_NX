/* dcr_boot.c -- plays the part of the APK's Java side, for Unity 5.6.4f1.
 *
 * The order is a Unity 5.x APK's own (UnityPlayer.smali; from dcr_sea_nx):
 *
 *   UnityPlayer.<clinit>     System.loadLibrary("main")   -> libmain JNI_OnLoad
 *   UnityPlayer.<init>       NativeLoader.load(nativeLibraryDir)
 *                              libmain: dlopen("<dir>/libunity.so") and call
 *                              its JNI_OnLoad, which RegisterNatives the
 *                              UnityPlayer natives (captured by jni_core.c)
 *                            initJni(context)
 *                            nativeFile(getPackageCodePath())  -- 5.6: the
 *                              APK the engine reads its data from (2017.4
 *                              asks for it itself); OBB files would follow,
 *                              this game has none (settings.xml useObb off)
 *                            nativeInitWWW(WWW.class)       -- 5.6 only: the
 *                              Java WWW downloader (jni_www.c), which is also
 *                              how the engine reads jar:file:// URLs
 *                            nativeInitWebRequest(UnityWebRequest.class)
 *   surfaceChanged           nativeRecreateGfxState(0, surface)
 *   onResume / focus         nativeResume(), nativeFocusChanged(true)
 *   UnityMain thread         nativeRender() while it returns true
 *
 * The 5.6 natives, as registered (the same as 2017.4's for everything the
 * lifecycle uses): initJni(Landroid/content/Context;)V -- three arguments
 * with env and thiz; nativeFile(Ljava/lang/String;)V;
 * nativeInitWWW(Ljava/lang/Class;)V; nativeRecreateGfxState(ILandroid/view/Surface;)V;
 * nativeRender()Z; nativeResume()V; nativePause()Z; nativeFocusChanged(Z)V;
 * nativeDone()V. There is no nativeSendSurfaceChangedEvent in this version.
 *
 * Applet lifecycle: on losing focus (HOME, sleep) the engine is paused, the
 * port's clock stops (bionic_time) and the vsync pump drops to a trickle; on
 * regaining focus that reverses. MIT.
 */
#include <dirent.h>
#include <string.h>
#include <strings.h>
#include <switch.h>

#include "config.h"
#include "dcr_config.h"
#include "dcr_input.h"
#include "dcr_path.h"
#include "dcr_setup.h"
#include "dcr_time.h"
#include "error.h"
#include "dcr_boost.h"
#include "dcr_jni_unity.h"
#include "gl_layer.h"
#include "rt_applet.h"
#include "so_util.h"
#include "su_video.h"
#include "tt2_mem.h"
#include "util.h"
#include "watchdog.h"

extern so_module main_mod, unity_mod, il2cpp_mod;
extern volatile int g_dcr_quit_requested;

int dcr_vsync_start(void);
void dcr_vsync_stop(void);
void dcr_vsync_set_paused(int paused);
void dcr_vsync_frame_start(void);
void dcr_vsync_report(void);
void dcr_boost_frame_begin(void);
void dcr_boost_frame_end(uint64_t frame);
void dcr_boost_report(void);
void dcr_boost_first_picture(void);
void dcr_boost_launch_tick(void);
void dcr_boost_cpu_report(void);
void dcr_prof_start(void);
void dcr_apkcache_report(void);
void dcr_io_report_readahead(void);
void dcr_prof_frame_begin(void);
void dcr_prof_frame_end(uint64_t frame);
void dcr_time_tick(void);
void dcr_il2cpp_report(void);
void dcr_il2cpp_video_done(void);
void *b_eglGetCurrentDisplay(void);
void *b_eglGetCurrentSurface(int which);
void *b_eglGetCurrentContext(void);

#define C_PLAYER "com/unity3d/player/UnityPlayer"
#define C_ACTIVITY "com/unity3d/player/UnityPlayerActivity"
#define LIB_DIR "/data/app/" DCR_PKG_NAME "-1/lib/arm"

typedef jint (*fn_onload)(void *vm, void *reserved);
typedef jboolean (*fn_nl_load)(void *env, void *clazz, void *path);
typedef void (*fn_ctx)(void *env, void *thiz, void *obj);
typedef void (*fn_recreate)(void *env, void *thiz, jint flag, void *surface);
typedef void (*fn_v)(void *env, void *thiz);
typedef jboolean (*fn_z)(void *env, void *thiz);
typedef void (*fn_vz)(void *env, void *thiz, jboolean b);

static struct {
  fn_ctx initJni, initWebRequest, initWWW, file;
  fn_recreate recreateGfxState;
  fn_z render, pause;
  fn_v resume, done, lowMemory;
  fn_vz focusChanged;
} U;

static void *g_thiz, *g_ctx, *g_surface;
static volatile uint64_t g_frames_done;

/* The window is portrait, the panel landscape: the display turns each frame.
 * Set at the first swap, since the boot log shares the window until then. */
static void *volatile g_egl_dpy, *volatile g_egl_surf, *volatile g_egl_ctx;

void port_gl_before_swap(void) {
  static int done;
  /* Unity draws on its own thread: a movie needs what is current there */
  g_egl_dpy = b_eglGetCurrentDisplay();
  g_egl_surf = b_eglGetCurrentSurface(0x3059 /* EGL_DRAW */);
  g_egl_ctx = b_eglGetCurrentContext();
  if (!done) {
    done = 1;
    nwindowSetTransform(nwindowGetDefault(), dcr_config()->tate_left ? HAL_TRANSFORM_ROT_270 : HAL_TRANSFORM_ROT_90);
  }
  su_vp_on_before_swap();
}

/* For the watchdog (the runtime's watchdog.c): frames completed. Whether a
 * pause is expected is the runtime's (rt_applet.c: focus, system screens). */
uint64_t dcr_boot_frames(void) { return g_frames_done; }
void dcr_watch_counters(void); /* dcr_watch.c */

static void *native(const char *name, int required) {
  void *p = jni_native(C_PLAYER, name);
  if (!p && required)
    debugPrintf("[boot] MISSING required native %s\n", name);
  else if (p)
    debugPrintf("[boot]   %-26s libunity+0x%lx\n", name,
                (unsigned long)((uintptr_t)p - (uintptr_t)unity_mod.load_virtbase));
  return p;
}

/* ---------------------------------------------------------- applet focus
 * The runtime (rt_applet.c) takes the HOME menu and sleep messages, flushes
 * the log and holds the clocks; the player is paused and resumed here. Both
 * run from rt_applet_poll() in the frame loop, on this thread. */
void port_focus_lost(void) {
  su_vp_set_paused(1);
  if (U.focusChanged) U.focusChanged(g_jni_env, g_thiz, 0);
  if (U.pause) U.pause(g_jni_env, g_thiz);
  dcr_vsync_set_paused(1);
}

void port_focus_gained(void) {
  dcr_vsync_set_paused(0);
  if (U.resume) U.resume(g_jni_env, g_thiz);
  if (U.focusChanged) U.focusChanged(g_jni_env, g_thiz, 1);
  su_vp_set_paused(0);
}

/* ------------------------------------------------------------------ boot */
static int load_engine(void) {
  fn_onload main_onload = (fn_onload)so_try_find_addr_rx(&main_mod, "JNI_OnLoad");
  if (!main_onload) {
    debugPrintf("[boot] libmain has no JNI_OnLoad\n");
    return -1;
  }
  jint ver = main_onload(g_jni_vm, NULL);
  debugPrintf("[boot] libmain JNI_OnLoad -> 0x%lx\n", (unsigned long)ver);

  fn_nl_load nl_load = (fn_nl_load)jni_native("com/unity3d/player/NativeLoader", "load");
  if (!nl_load) {
    debugPrintf("[boot] NativeLoader.load was not registered by libmain\n");
    return -1;
  }
  JObj *dir = jni_str(LIB_DIR);
  jboolean ok = nl_load(g_jni_env, jni_class("com/unity3d/player/NativeLoader")->obj, dir);
  jni_release(dir);
  debugPrintf("[boot] NativeLoader.load(\"%s\") -> %d\n", LIB_DIR, ok);
  return ok ? 0 : -1;
}

static int resolve_natives(void) {
  debugPrintf("[boot] UnityPlayer natives:\n");
  U.initJni = (fn_ctx)native("initJni", 1);
  U.recreateGfxState = (fn_recreate)native("nativeRecreateGfxState", 1);
  U.render = (fn_z)native("nativeRender", 1);
  U.resume = (fn_v)native("nativeResume", 0);
  U.pause = (fn_z)native("nativePause", 0);
  U.done = (fn_v)native("nativeDone", 0);
  U.focusChanged = (fn_vz)native("nativeFocusChanged", 0);
  U.initWebRequest = (fn_ctx)native("nativeInitWebRequest", 0);
  U.initWWW = (fn_ctx)native("nativeInitWWW", 0);
  U.file = (fn_ctx)native("nativeFile", 0);
  U.lowMemory = (fn_v)native("nativeLowMemory", 0);
  return (U.initJni && U.recreateGfxState && U.render) ? 0 : -1;
}

/* The game's expansion files (main or any *.obb, then optional patch.*.obb),
 * from <game folder>/obb/ (dcr_path.c + port_path_fixup() map
 * /storage/emulated/0/Android/obb/<package>/ there), each to nativeFile as
 * the Android path. None found: the player is told, the engine goes on. */
#define OBB_DIR "/storage/emulated/0/Android/obb/" DCR_PKG_NAME
static void give_obb_files(void) {
  char dir[320];
  rt_root_path(dir, sizeof dir, "obb");
  int given = 0;

  char main_obb[DCR_PATH_MAX];
  if (tt2_find_main_obb(main_obb, sizeof main_obb)) {
    const char *base = strrchr(main_obb, '/');
    base = base ? base + 1 : main_obb;
    char path[400];
    snprintf(path, sizeof path, "%s/%.255s", OBB_DIR, base);
    JObj *s = jni_str(path);
    debugPrintf("[boot] nativeFile(%s)\n", path);
    U.file(g_jni_env, g_thiz, s);
    jni_release(s);
    given++;
  }

  DIR *d = opendir(dir);
  if (d) {
    struct dirent *e;
    char best_patch[256] = "";
    while ((e = readdir(d)) != NULL) {
      const char *n = e->d_name;
      const size_t len = strlen(n);
      if (strncmp(n, "patch.", 6) || len < 7 || strcasecmp(n + len - 4, ".obb") ||
          !strstr(n, DCR_PKG_NAME))
        continue;
      if (!best_patch[0] || strcmp(n, best_patch) > 0)
        snprintf(best_patch, sizeof best_patch, "%.255s", n);
    }
    closedir(d);
    if (best_patch[0]) {
      char path[400];
      snprintf(path, sizeof path, "%s/%.255s", OBB_DIR, best_patch);
      JObj *s = jni_str(path);
      debugPrintf("[boot] nativeFile(%s)\n", path);
      U.file(g_jni_env, g_thiz, s);
      jni_release(s);
      given++;
    }
  }

  if (!given)
    debugPrintf("[boot] WARNING: no .obb found in %s (e.g. obb/obb.obb): game data is missing\n", dir);
}

int dcr_boot_run(void) {
  jni_init();
  jni_looper_bind_engine(); /* this thread plays UnityMain: Handler() here posts to it */
  dcr_watchdog_start();     /* log flushing + hang reports from here on */
  dcr_watch_counters();     /* JIT, signal and GC counters in its reports (dcr_watch.c) */
  if (load_engine() != 0 || resolve_natives() != 0)
    fatal_error("El motor de Mini Titanes 2 no pudo iniciar (revisa debug.log).\n\n"
                "Verifica que el .apk (ej. game.apk) y el .obb (ej. obb/obb.obb)\n"
                "correspondan a la misma copia de Mini Titanes 2.");

  dcr_input_init();
  g_thiz = jni_singleton(C_PLAYER);
  g_ctx = jni_singleton(C_ACTIVITY);
  g_surface = jni_singleton("android/view/Surface");

  debugPrintf("[boot] initJni\n");
  U.initJni(g_jni_env, g_thiz, g_ctx);
  debugPrintf("[boot] initJni returned\n");
  if (U.file) {
    /* Context.getPackageCodePath(): the APK, as Android names it (dcr_path.c
     * maps it to game.apk). */
    JObj *apk = jni_str(DCR_ANDROID_APK);
    debugPrintf("[boot] nativeFile(%s)\n", DCR_ANDROID_APK);
    U.file(g_jni_env, g_thiz, apk);
    jni_release(apk);
    /* settings.xml useObb: UnityPlayer then gives the expansion files it
     * finds in Context.getObbDir(), the main one first. */
    give_obb_files();
  }
  if (U.initWWW)
    U.initWWW(g_jni_env, g_thiz, jni_class("com/unity3d/player/WWW")->obj);
  if (U.initWebRequest)
    U.initWebRequest(g_jni_env, g_thiz, jni_class("com/unity3d/player/UnityWebRequest")->obj);

  /* The pump runs before any graphics call: the engine can reach WaitVSync
   * from inside surface setup, and nothing else raises the counter. */
  if (dcr_vsync_start() != 0)
    debugPrintf("[boot] WARNING: no vsync pump; the first frame will wait for ever\n");

  debugPrintf("[boot] nativeRecreateGfxState(0, surface)\n");
  U.recreateGfxState(g_jni_env, g_thiz, 0, g_surface);

  /* The focus messages (HOME, sleep) are the runtime's from boot on
   * (rt_applet.c); they reach the player from the frame loop. */
  if (U.resume) U.resume(g_jni_env, g_thiz);
  if (U.focusChanged) U.focusChanged(g_jni_env, g_thiz, 1);

  dcr_prof_start();
  debugPrintf("[boot] entering the frame loop\n");
  uint64_t frames = 0;
  while (appletMainLoop() && !g_dcr_quit_requested) {
    rt_applet_poll();
    if (!rt_focused()) {
      svcSleepThread(50000000ll);
      continue;
    }
    /* The vsync this frame will start on, THEN input: the engine drains its
     * input queue before it waits for vsync (dcr_vsync.c), so polling after
     * the wait is what makes a press count from the frame it happened in. */
    dcr_vsync_frame_start();
    dcr_input_frame();
    jni_looper_run_engine(); /* what the engine posted to its own looper */
    dcr_boost_frame_begin();
    dcr_prof_frame_begin();
    jboolean alive = U.render(g_jni_env, g_thiz);
    if (su_vp_tick())
      dcr_il2cpp_video_done();
    if (su_video_pending()) {
      /* Handheld.PlayFullScreenMovie: the Java side paused the player, played
       * the movie over it and resumed it after (su_video.c). The engine lets
       * go of its GL context when paused: the movie takes it, on this thread */
      if (U.pause)
        U.pause(g_jni_env, g_thiz);
      su_video_play(g_egl_dpy, g_egl_surf, g_egl_ctx);
      if (U.resume)
        U.resume(g_jni_env, g_thiz);
    }
    dcr_prof_frame_end(frames + 1);
    dcr_boost_frame_end(frames + 1);
    dcr_time_tick();
    frames++;
    /* the start-up boost goes on through the logos until the title menu (dcr_boost.c) */
    static int s_started;
    if (!s_started && (dcr_gl_frames() > 0 || frames >= 600)) {
      s_started = 1;
      dcr_boost_first_picture();
    }
    dcr_boost_launch_tick();
    g_frames_done = frames;
    if (frames % 60 == 0)
      log_console_update();
    if (frames <= 3 || frames % 600 == 0) {
      /* Presented frames per second of wall time since the last report. */
      static u64 last_tick, first_tick;
      static unsigned long last_presented;
      u64 tick = armGetSystemTick();
      if (!first_tick)
        first_tick = tick;
      unsigned long presented = (unsigned long)dcr_gl_frames();
      double fps = last_tick ? (double)(presented - last_presented) * 1e9 /
                                   (double)armTicksToNs(tick - last_tick)
                             : 0.0;
      last_tick = tick;
      last_presented = presented;
      /* the RTC, independent of the tick counter every other clock here uses */
      static u64 rtc0;
      u64 rtc = 0;
      timeGetCurrentTime(TimeType_LocalSystemClock, &rtc);
      if (!rtc0)
        rtc0 = rtc;
      debugPrintf("[boot] frame %llu (alive=%d, presented %lu, %.1f fps; RTC +%llu s, ticks +%llu s)\n",
                  (unsigned long long)frames, alive, presented, fps,
                  (unsigned long long)(rtc - rtc0),
                  (unsigned long long)(armTicksToNs(tick - first_tick) / 1000000000ull));
      dcr_il2cpp_report();
      if (frames % 600 == 0) {
        if (dcr_config()->log_sounds) {
          void dcr_fmod_census(char *out, size_t cap);
          static char census[300];
          dcr_fmod_census(census, sizeof census);
          if (census[0])
            debugPrintf("[fmod] %s\n", census);
        }
        dcr_vsync_report();
        dcr_boost_report();
        if (frames == 600 || frames % 3600 == 0) /* the first call only takes a snapshot */
          dcr_boost_cpu_report();
        dcr_apkcache_report();
        if (frames == 600)
          dcr_io_report_readahead();
      }
    }
    /* From here the log goes to a RAM ring, written out every 300 frames (and
     * on HOME / exit / crash): a line flushed to the SD card per call, every
     * frame, costs real frame time. */
    if (frames == 3)
      log_set_quiet(1);
    else if (frames % 300 == 0)
      log_flush_ring();
    if (!alive && frames > 1) {
      debugPrintf("[boot] nativeRender reported the player finished\n");
      break;
    }
  }
  debugPrintf("[boot] leaving the frame loop after %llu frames\n", (unsigned long long)frames);
  log_set_quiet(0);
  log_flush_ring();
  rt_applet_stop();
  if (U.pause) U.pause(g_jni_env, g_thiz);
  dcr_vsync_stop();
  if (U.done) U.done(g_jni_env, g_thiz);
  return 0;
}
