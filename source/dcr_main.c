/* dcr_main.c -- Mini Titanes 2 part of the boot (the runtime's main.c
 * runs the rest: runtime/source/main.c).
 *
 * port_load() goes from the APK to the game's first code: setup, the three
 * modules loaded and bound, the patches and hooks. port_run() runs the
 * constructors in Android's order and then the player. The order here
 * matters; each step says why it is where it is. MIT.
 */
#include <dirent.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <switch.h>
#include <sys/stat.h>

#include "config.h"
#include "dcr_config.h"
#include "dcr_patches.h"
#include "dcr_path.h"
#include "dcr_setup.h"
#include "emu_fixups.h"
#include "error.h"
#include "imports.h"
#include "rt_boot.h"
#include "so_util.h"
#include "tt2_mem.h"
#include "util.h"

int dcr_time_install(void);
int dcr_il2cpp_install(void);
void dcr_il2cpp_video_install(void);
void dcr_il2cpp_shop_font_install(void);
int dcr_vsync_init(void);
int dcr_boot_run(void);
void dcr_fmod_patch_voices(void);
void dcr_fmod_patch_rate(void);
void dcr_audio_selftest(void);

so_module main_mod, unity_mod, il2cpp_mod;

/* ------------------------------------------------------------- boot report */
extern volatile uint32_t __dcr_reloc_diag[16] __attribute__((visibility("hidden")));

void port_report_boot(void) {
  if (__dcr_reloc_diag[1]) /* test build (DCR_TEST_ALIAS_RELOC) only */
    debugPrintf("[reloc] alias test: result 0x%lx (a11a5 = OK) handle 0x%lx fail rc 0x%lx at %08lx"
                " | blk %08lx+%lx -> %08lx | blk %08lx+%lx -> %08lx | blk %08lx+%lx -> %08lx"
                " | RX view sees patch: %lu ok, %lu stale\n",
                (unsigned long)__dcr_reloc_diag[0], (unsigned long)__dcr_reloc_diag[1],
                (unsigned long)__dcr_reloc_diag[2], (unsigned long)__dcr_reloc_diag[3],
                (unsigned long)__dcr_reloc_diag[4], (unsigned long)__dcr_reloc_diag[5],
                (unsigned long)__dcr_reloc_diag[6], (unsigned long)__dcr_reloc_diag[7],
                (unsigned long)__dcr_reloc_diag[8], (unsigned long)__dcr_reloc_diag[9],
                (unsigned long)__dcr_reloc_diag[10], (unsigned long)__dcr_reloc_diag[11],
                (unsigned long)__dcr_reloc_diag[12], (unsigned long)__dcr_reloc_diag[13],
                (unsigned long)__dcr_reloc_diag[14]);
  if (tt2_large_pool_size() > 0)
    debugPrintf("[heap] large-mmap pool %u MB @ %p (for >= 1 MB mappings)\n",
                (unsigned)(tt2_large_pool_size() >> 20), (void *)tt2_large_pool_base());
}

const char *port_apk_help(void) {
  return "Copia el archivo .apk de Mini Titanes 2 (v1.1.10) en esta carpeta\n"
         "(cualquier nombre, por ejemplo: game.apk) y su archivo .obb dentro de\n"
         "obb/ (cualquier nombre, por ejemplo: obb/obb.obb).\n"
         "Ejecuta el juego desde un forwarder (.nsp) en el menu HOME.";
}

/* Auto-detect the main *.obb file in <root>/obb/, regardless of filename.
 * Priority: main.*<pkg>*.obb > main.*.obb > any regular non-empty *.obb. */
int tt2_find_main_obb(char *out, size_t cap) {
  static Mutex g_obb_lock;
  static char g_cached_obb[DCR_PATH_MAX];
  static int g_obb_checked;

  mutexLock(&g_obb_lock);
  if (!g_obb_checked) {
    g_obb_checked = 1;
    char dir[DCR_PATH_MAX];
    snprintf(dir, sizeof dir, "%s/obb", dcr_game_root());
    DIR *d = opendir(dir);
    if (d) {
      struct dirent *e;
      int best_prio = 0;
      off_t best_size = -1;
      char best_name[256] = "";
      while ((e = readdir(d)) != NULL) {
        const char *nm = e->d_name;
        size_t nl = strlen(nm);
        if (nm[0] == '.' || nl < 5 || strcasecmp(nm + nl - 4, ".obb") != 0)
          continue;
        if (!strncasecmp(nm, "patch.", 6))
          continue;
        char full[DCR_PATH_MAX + 280];
        snprintf(full, sizeof full, "%s/%s", dir, nm);
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
          continue;
        int prio = (!strncasecmp(nm, "main.", 5) && strstr(nm, DCR_PKG_NAME)) ? 3
                 : !strncasecmp(nm, "main.", 5) ? 2 : 1;
        int take = 0;
        if (prio > best_prio)
          take = 1;
        else if (prio == best_prio) {
          if (prio >= 2)
            take = strcmp(nm, best_name) > 0;
          else
            take = st.st_size > best_size;
        }
        if (take) {
          best_prio = prio;
          best_size = st.st_size;
          snprintf(best_name, sizeof best_name, "%.255s", nm);
        }
      }
      closedir(d);
      if (best_name[0])
        snprintf(g_cached_obb, sizeof g_cached_obb, "%s/%.255s", dir, best_name);
    }
  }
  int found = g_cached_obb[0] != 0;
  if (found && out && cap)
    snprintf(out, cap, "%s", g_cached_obb);
  mutexUnlock(&g_obb_lock);
  return found;
}

const char *port_path_fixup(const char *real, char *out, size_t cap) {
  if (!real || !out || !cap)
    return real;
  char pre[DCR_PATH_MAX + 8];
  snprintf(pre, sizeof pre, "%s/obb/", dcr_game_root());
  size_t plen = strlen(pre);
  if (strncmp(real, pre, plen) != 0)
    return real;
  const char *name = real + plen;
  if (!name[0] || strchr(name, '/') != NULL)
    return real;
  size_t nlen = strlen(name);
  if (nlen < 5 || strcasecmp(name + nlen - 4, ".obb") != 0 || !strncasecmp(name, "patch.", 6))
    return real;
  struct stat st;
  if (stat(real, &st) == 0 && S_ISREG(st.st_mode))
    return real;
  char obb[DCR_PATH_MAX];
  if (tt2_find_main_obb(obb, sizeof obb)) {
    static int logged;
    if (!logged++)
      debugPrintf("[path] OBB autodetectado: %s -> %s\n", real, obb);
    snprintf(out, cap, "%s", obb);
    return out;
  }
  return real;
}

/* The paths worth a log line: Unity's asset bundles and its reads inside the
 * APK or OBB. Its routine probes under assets/bin/Data are not news. */
int dcr_path_traced(const char *p) {
  if (!dcr_config()->log_io)
    return 0;
  if (!p || strstr(p, "/assets/bin/Data/"))
    return 0;
  return strstr(p, "AssetBundles") || strstr(p, "jar:") || strstr(p, ".apk/") ||
         strstr(p, ".apk!") || strstr(p, "StreamingAssets") || strstr(p, ".obb");
}

/* The runtime's default would run the shared audout test; dcr_audio.c has
 * its own output (FMOD's pump), tested the same way. */
void port_audio_selftest(void) { dcr_audio_selftest(); }

/* ----------------------------------------------------------------- modules */
/* Under an emulator a module runs where it is staged; libunity is staged with
 * room behind it for the instruction stubs of emu_fixups.c (branch range). */
#define EMU_POOL_BYTES 0x10000u
static uint32_t *g_emu_pool;

static int load_module(so_module *mod, const char *name) {
  char path[512];
  snprintf(path, sizeof path, "%s/%s", dcr_game_root(), name);
  void *base = NULL;
  size_t max = PORT_SO_REGION_BYTES;
  if (dcr_is_emulator() && mod == &unity_mod && (base = memalign(0x1000, PORT_SO_REGION_BYTES)))
    max = PORT_SO_REGION_BYTES - EMU_POOL_BYTES;
  int rc = so_load(mod, path, base, max);
  if (rc < 0) {
    const char *why = rc == -1 ? "cannot open it, or it is not a 32-bit ARM ELF"
                    : rc == -2 ? "out of memory"
                    : rc == -3 ? "larger than PORT_SO_REGION_BYTES"
                    : rc == -4 ? "too many program headers" : "?";
    debugPrintf("[boot] so_load(%s) failed rc=%d: %s\n", path, rc, why);
    return -1;
  }
  if (base) {
    g_emu_pool = (uint32_t *)((uint8_t *)base + mod->load_size);
    memset(g_emu_pool, 0, EMU_POOL_BYTES);
  }
  so_relocate(mod);
  return 0;
}

/* Imports are bound once every module is loaded: libunity
 * reaches libil2cpp through dlsym. */
static void resolve_module(so_module *mod, const char *name) {
  int missing = so_resolve(mod, dcr_imports, dcr_imports_count, 1);
  debugPrintf("[boot] %-12s %6u KB  staged %p -> code %p  (%d unresolved imports)\n", name,
              (unsigned)(mod->load_size >> 10), mod->load_base, mod->load_virtbase, missing);
}

int port_load(const char *apk) {
  /* libmain/libunity/libil2cpp and classes.txt, from the APK when they are
   * missing or it has changed (dcr_setup_plan.c) */
  dcr_setup_from_apk(apk);
  if (load_module(&main_mod, DCR_LIB_MAIN) < 0 ||
      load_module(&unity_mod, DCR_LIB_UNITY) < 0 ||
      load_module(&il2cpp_mod, DCR_LIB_IL2CPP) < 0)
    fatal_error("No se pudieron cargar las librerias de Mini Titanes 2 desde %s.\n\n"
                "Se extraen automaticamente del .apk (lib/armeabi-v7a/) al iniciar: borra\n"
                "libmain.so, libunity.so, libil2cpp.so y .setup para extraerlas de nuevo.",
                dcr_game_root());

  resolve_module(&main_mod, DCR_LIB_MAIN);
  resolve_module(&unity_mod, DCR_LIB_UNITY);
  resolve_module(&il2cpp_mod, DCR_LIB_IL2CPP);
  if (dcr_is_emulator()) {
    /* EMULATOR ONLY: instructions Ryujinx's A32 decoder lacks (emu_fixups.c);
     * libunity first, then this program (RT_EMU_FIXUPS 0 keeps this order) */
    if (g_emu_pool)
      dcr_emu_fix_module(&unity_mod, g_emu_pool, EMU_POOL_BYTES / 4);
    dcr_emu_fix_self();
  }

  so_finalize(&main_mod);
  so_finalize(&unity_mod);
  so_finalize(&il2cpp_mod);
  so_flush_caches(&main_mod);
  so_flush_caches(&unity_mod);
  so_flush_caches(&il2cpp_mod);
  debugPrintf("[boot] modules mapped RX/RW\n");

  /* Patches and hooks go in before any engine code runs (init_array first). */
  dcr_patches_apply(); /* Choreographer VSYNC enable/stop -> bx lr */
#if DCR_PATCH_FMOD
  if (dcr_config()->sound_priority)
    dcr_fmod_patch_voices(); /* FMOD: 64 real voices, not 32 (dcr_fmod.c) */
  if (dcr_config()->mix_48k)
    dcr_fmod_patch_rate(); /* FMOD mixes at 48 kHz, as on a phone (dcr_fmod.c) */
#endif

  dcr_time_install(); /* 11 Time icalls + 4 TimeManager entries */
  dcr_vsync_init();   /* WaitVSync's mutex/cond/counter */
  dcr_il2cpp_install(); /* Boehm GC bridge */
  dcr_il2cpp_video_install(); /* the intro, through su_video.c */
  dcr_il2cpp_shop_font_install(); /* per-box font material on shop boxes */
  return 0;
}

/* Android runs a library's constructors when it is loaded: libmain first
 * (System.loadLibrary), then libunity (dlopen from libmain), then libmono
 * (dlopen from libunity during player start-up). */
void port_run(void) {
  so_execute_init_array(&main_mod);
  so_execute_init_array(&unity_mod);
  so_execute_init_array(&il2cpp_mod);
  debugPrintf("[boot] module constructors done\n");
  dcr_boot_run();
}
