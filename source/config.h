/* config.h -- Mini Titanes 2's own build-wide constants
 * (the runtime's settings are in port_config.h).
 *
 * Unity 2018.4.27f1, IL2CPP backend, armeabi-v7a; the data is in the expansion
 * file (cualquier .obb en obb/). MIT.
 */
#ifndef DCR_CONFIG_H
#define DCR_CONFIG_H

#include "rt_settings.h"

/* The game's modules, and where Unity's data is inside the APK. */
#define DCR_LIB_MAIN    "libmain.so"
#define DCR_LIB_UNITY   "libunity.so"
#define DCR_LIB_IL2CPP  "libil2cpp.so"
#define DCR_DATA_DIR    "assets/bin/Data"
#define DCR_PKG_NAME    PORT_PACKAGE

/* Feature switches wired against TT2 offsets. */
#define DCR_PATCH_CHOREOGRAPHER 1   /* no Java looper here: pumped by dcr_vsync.c */
#define DCR_PATCH_VSYNC         1   /* pump the vsync counter from a thread      */
#define DCR_TIME_ICALL_HOOKS    1   /* hook the 11 Time icalls                   */
#define DCR_PATCH_FMOD          0   /* disabled: TT1 Unity 2017.4.17f1 RVAs in dcr_fmod.c */
#define DCR_PATCH_IL2CPP_GC        1 /* TT2 libil2cpp.so Boehm GC bridge */
#define DCR_PATCH_IL2CPP_VIDEO     1 /* TT2 libil2cpp.so VideoPlayer RVAs in il2cpp_rt.c */
#define DCR_PATCH_IL2CPP_SHOP_FONT 1 /* TT2 libil2cpp.so ShopController.AddSharedFontMaterial fix */


#endif /* DCR_CONFIG_H */
