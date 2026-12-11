/* port_config.h -- Mini Titanes 2 settings for the
 * android32 runtime (taken over from aks796's dcr_sea_nx).
 *
 * Macros only: the runtime's C files, its assembly and the launcher all read
 * this (runtime/source/rt_settings.h). What each setting does is next to its
 * default in the runtime; runtime/docs/ lists them all. MIT.
 */
#ifndef PORT_CONFIG_H
#define PORT_CONFIG_H

/* ------------------------------------------------------------------ the game */
#define PORT_TITLE    "Mini Titanes 2"
#define PORT_NAME     "minititanes2_nx"
#define PORT_PACKAGE  "com.turner.ttgfigures2"
#define PORT_BANNER   "minititanes2_nx: Mini Titanes 2 (Unity 2018.4.27f1 / IL2CPP, armeabi-v7a)"
/* each module has a region: libil2cpp is ~40.9 MB in memory, with room;
 * under-reserving shows up as so_load() -3 */
#define PORT_SO_REGION_BYTES (64u * 1024 * 1024)

/* The APK, by its package (any filename). The game's data is in its expansion
 * file (*.obb, any filename) inside obb/ of the game folder (dcr_path.c and
 * port_path_fixup() map Android/obb/<package>/ there). */
#define PORT_APK_DESC "Mini Titanes 2 (armeabi-v7a)"
#define PORT_APK_ROLES                                                                        \
  {.what = "Mini Titanes 2", .name = "game.apk",                                              \
   .package = "com.turner.ttgfigures2", .flags = RT_APK_HIGHEST_VERSION}
#define PORT_LAUNCHER_START_NOTE "(el primer inicio extrae las librerias de Mini Titanes 2 desde el APK)"
#define PORT_LAUNCHER_BYLINE     "v1.0.0 por jcampos6098-ops (basado en teenytitans_nx y android32)"

/* ------------------------------------------------------------------ libc */
#define RT_PROC_COMM        "turner.ttgfig2"
#define RT_DL_HAS_OPENSLES  0 /* FMOD falls back to its Java output (dcr_audio.c) */
#define RT_ZLIB_HOLDBACK    0

/* ------------------------------------------------------------------ JNI, NDK */
#define RT_JNI_UNHANDLED_INSTANCE_SINGLETON   1 /* Unity's C# plugins */
#define RT_JNI_UNHANDLED_BUILDER_RETURNS_SELF 1
#define RT_LOOPER_MAIN_IMPLICIT               0

/* ------------------------------------------------------------------ frames */
#define RT_GL_SWAP_ENDS_FRAME 0 /* the frame is nativeRender (dcr_boot.c) */
#define RT_CAPTURE_TRIES      300
#define RT_BOOST_LAUNCH_AFTER_PICTURE_MS 25000
#define RT_MAIN_THREAD_NAME   "UnityMain"
#define RT_PAD_MAX_PLAYERS    1

/* ------------------------------------------------------------------ watchdog */
#define RT_WATCHDOG_PRIO 0x1C
#define RT_WATCHDOG_CORE 2
#define RT_WATCHDOG_BOOT 1

/* ------------------------------------------------------------------ files */
#define RT_PATH_CWD_RELATIVE   0
#define RT_DIRCACHE            0 /* Unity probes and writes under data/ */
#define RT_MANIFEST_LOG_PREFIX "unity"
#define RT_EMU_FIXUPS          0 /* its self-fix runs after the module fix (dcr_main.c) */

/* ------------------------------------------------------------------ memory */
#define RT_GFX_RESERVE_MB       32u           /* headroom outside svcSetHeapSize for kernel/nvmap */
#define RT_APKCACHE_MAX_BLOCKS  1024          /* 128 MB shared RAM block cache (APK + OBBs) */
#define RT_APKCACHE_KEEP_FREE   (384u << 20)  /* stop growing cache if < 384 MB free in dlmalloc */

/* ------------------------------------------------------------------ I/O */
#define RT_IO_READAHEAD         1             /* 16 KB..256 KB read-ahead for non-cached RO files */

#endif
