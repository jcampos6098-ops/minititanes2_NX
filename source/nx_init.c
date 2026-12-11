/* nx_init.c -- libnx32 start-up overrides: heap sizing and service bring-up
 * (Mini Titanes 2 override).
 *
 * Overrides runtime/source/nx_init.c to:
 *   - cap svcSetHeapSize just under 2 GiB (1984 MiB, matching PORT_NPDM_ADDRSPACE=2)
 *     instead of dying or overflowing signed 32-bit offsets;
 *   - step down by 64 MiB first on svcSetHeapSize retry so Horizon grants the
 *     maximum available heap rather than immediately halving;
 *   - guard against 32-bit address wraparound on (addr + size);
 *   - carve a dedicated 384 MiB large-mmap pool from the top of the heap when
 *     >= 1408 MiB is granted, isolating large >= 1 MiB mmaps from dlmalloc/nouveau.
 * MIT.
 */
#include <string.h>
#include <switch.h>

#include "rt_settings.h"
#include "nx_init.h"
#include "tt2_mem.h"

#ifndef RT_OWN_WINDOW
#define RT_OWN_WINDOW 1
#endif

NxInitInfo g_nxinit;

static uintptr_t g_large_base;
static size_t g_large_size;

uintptr_t tt2_large_pool_base(void) { return g_large_base; }
size_t tt2_large_pool_size(void) { return g_large_size; }

void __libnx_initheap(void) {
  u64 total = 0, used = 0, heap_region = 0;
  svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
  svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
  svcGetInfo(&heap_region, InfoType_HeapRegionSize, CUR_PROCESS_HANDLE, 0);

  u64 want = total > used ? total - used : 0;
  const u64 reserve = (u64)RT_GFX_RESERVE_MB << 20;
  want = want > reserve ? want - reserve : want / 2;
  if (heap_region) {
    u64 region_cap = heap_region > reserve ? heap_region - reserve : heap_region;
    if (want > region_cap)
      want = region_cap;
  }
  const u64 max_32bit_heap = 1984ull << 20; /* < 2 GiB: keeps mallinfo/sbrk signed arithmetic safe */
  if (want > max_32bit_heap)
    want = max_32bit_heap;
  want &= ~0x1FFFFFull; /* svcSetHeapSize granularity is 2 MiB */

  void *addr = NULL;
  u64 size = want;
  Result rc = svcSetHeapSize(&addr, (u32)size);
  if (R_FAILED(rc)) {
    for (u64 next = size > (64ull << 20) ? size - (64ull << 20) : 0;
         next >= (256ull << 20) && R_FAILED(rc);
         next = next > (64ull << 20) ? next - (64ull << 20) : 0) {
      size = next & ~0x1FFFFFull;
      rc = svcSetHeapSize(&addr, (u32)size);
    }
    for (u64 next = size >> 1; next >= (32ull << 20) && R_FAILED(rc); next >>= 1) {
      size = next & ~0x1FFFFFull;
      rc = svcSetHeapSize(&addr, (u32)size);
    }
    if (R_FAILED(rc))
      diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_HeapAllocFailed));
  }

  while ((u64)(uintptr_t)addr + size >= 0x100000000ull && size > (64ull << 20)) {
    u64 next = size - (2ull << 20);
    void *naddr = NULL;
    if (R_FAILED(svcSetHeapSize(&naddr, (u32)next)))
      break;
    addr = naddr;
    size = next;
  }

  u64 dlmalloc_size = size;
  if (size >= (1408ull << 20)) {
    g_large_size = 384u << 20;
    dlmalloc_size = size - g_large_size;
    g_large_base = (uintptr_t)((char *)addr + (size_t)dlmalloc_size);
  } else {
    g_large_base = 0;
    g_large_size = 0;
  }

  extern char *fake_heap_start;
  extern char *fake_heap_end;
  fake_heap_start = (char *)addr;
  fake_heap_end = (char *)addr + (size_t)dlmalloc_size;

  g_nxinit.total = total;
  g_nxinit.used = used;
  g_nxinit.heap_region = heap_region;
  g_nxinit.heap = dlmalloc_size;
  g_nxinit.heap_base = (uintptr_t)addr;
}

/* ---- the default window ---- */
#if RT_OWN_WINDOW
static ViDisplay g_vi_display;
static ViLayer g_vi_layer;
static NWindow g_default_win;

NWindow *nwindowGetDefault(void) { return &g_default_win; }
ViDisplay *dcr_vi_display(void) { return g_vi_display.initialized ? &g_vi_display : NULL; }

void __nx_win_init(void) {
  Result rc = viInitialize(ViServiceType_Default);
  if (R_SUCCEEDED(rc)) {
    rc = viOpenDefaultDisplay(&g_vi_display);
    if (R_SUCCEEDED(rc)) {
      rc = viCreateLayer(&g_vi_display, &g_vi_layer);
      if (R_SUCCEEDED(rc)) {
        rc = viSetLayerScalingMode(&g_vi_layer, ViScalingMode_FitToLayer);
        if (R_SUCCEEDED(rc)) {
          rc = nwindowCreateFromLayer(&g_default_win, &g_vi_layer);
          if (R_SUCCEEDED(rc))
            nwindowSetDimensions(&g_default_win, 1280, 720);
        }
        if (R_FAILED(rc))
          viCloseLayer(&g_vi_layer);
      }
      if (R_FAILED(rc))
        viCloseDisplay(&g_vi_display);
    }
    if (R_FAILED(rc))
      viExit();
  }
  if (R_FAILED(rc))
    diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_BadGfxInit));
}

void __nx_win_exit(void) {
  nwindowClose(&g_default_win);
  viCloseLayer(&g_vi_layer);
  viCloseDisplay(&g_vi_display);
  viExit();
}
#else
void __nx_win_init(void);
void __nx_win_exit(void);
ViDisplay *dcr_vi_display(void) { return nwindowGetDefaultDisplay(); }
#endif

void __appInit(void) {
  g_nxinit.rc_sm = smInitialize();
  if (R_FAILED(g_nxinit.rc_sm))
    diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_SM));

  if (R_SUCCEEDED(setsysInitialize())) {
    SetSysFirmwareVersion fw;
    if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw)))
      hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
    setsysExit();
  }

  g_nxinit.rc_applet = appletInitialize();
  g_nxinit.rc_hid = hidInitialize();
  g_nxinit.rc_time = timeInitialize();
  g_nxinit.rc_fs = fsInitialize();
  if (R_SUCCEEDED(g_nxinit.rc_fs))
    g_nxinit.rc_sdmc = fsdevMountSdmc();
  else
    g_nxinit.rc_sdmc = g_nxinit.rc_fs;

  __nx_win_init();
}

void __appExit(void) {
  __nx_win_exit();
  fsdevUnmountAll();
  fsExit();
  if (R_SUCCEEDED(g_nxinit.rc_time))
    timeExit();
  hidExit();
  appletExit();
  smExit();
}
