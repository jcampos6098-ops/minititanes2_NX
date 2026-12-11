/* config.h -- Mini Titanes 2's own build-wide constants
 * (the runtime's settings are in port_config.h).
 *
 * Unity 2018.4.27f1, IL2CPP backend, armeabi-v7a; the data is in the expansion
 * file (main.<version>.com.turner.ttgfigures2.obb). MIT.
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

/* Feature switches wired against TT1 offsets: disabled for clean TT2 initial boot. */
#define DCR_PATCH_CHOREOGRAPHER 0   /* disabled: TT1 Unity 2017.4.36f1 RVAs in dcr_offsets.h */
#define DCR_PATCH_VSYNC         0   /* disabled: TT1 Unity 2017.4.36f1 RVAs in dcr_offsets.h */
#define DCR_TIME_ICALL_HOOKS    0   /* disabled: TT1 Unity 2017.4.36f1 RVAs in dcr_offsets.h */
#define DCR_PATCH_FMOD          0   /* disabled: TT1 Unity 2017.4.17f1 RVAs in dcr_fmod.c */
#define DCR_PATCH_IL2CPP_GC     0   /* disabled: TT1 1.2.7 libil2cpp.so RVAs in il2cpp_rt.c */
#define DCR_PATCH_IL2CPP_VIDEO  0   /* disabled: TT1 1.2.7 libil2cpp.so RVAs in il2cpp_rt.c */


#endif /* DCR_CONFIG_H */
