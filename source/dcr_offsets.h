/* Mini Titanes 2 (Unity 2018.4.27f1 IL2CPP) libunity.so offsets & guards.
 *
 *   libunity.so  Unity 2018.4.27f1 (IL2CPP)  BuildID 1b0132326e865a4cfec47f18449cddf005aa9d0a
 *   libil2cpp.so                             BuildID f79c9d612a89a6e7e35f01818da043f166810f36
 *
 * Every RVA carries the game's own leading words as a guard; consumers
 * verify before writing and SKIP on mismatch.
 */
#ifndef DCR_OFFSETS_H
#define DCR_OFFSETS_H
#include <stdint.h>

typedef struct { const char *name; uint32_t rva; uint32_t guard[4]; } DcrSite;
#define DCR_NSITES(a) ((int)(sizeof(a) / sizeof((a)[0])))

#define DCR_UNITY_BUILD_ID "1b0132326e865a4cfec47f18449cddf005aa9d0a"
#define DCR_MONO_BUILD_ID  "-"

/* ===== TIME: 4 TimeManager entry points ===== */
#define DCR_RVA_GetTimeManager           0x049dff4u
static const uint32_t DCR_GUARD_GetTimeManager[4] = { 0xe92d4800u, 0xe3a00007u, 0xeb00d7ccu, 0xe8bd8800u };
#define DCR_RVA_GetRealtimeSinceStartup  0x049de90u
static const uint32_t DCR_GUARD_GetRealtimeSinceStartup[4] = { 0xe92d4010u, 0xe1a04000u, 0xeb080c68u, 0xedd40b36u };
#define DCR_RVA_SetTimeScale             0x049dd90u
static const uint32_t DCR_GUARD_SetTimeScale[4] = { 0xe92d4010u, 0xe24dd050u, 0xe59f20e0u, 0xee001a10u };
#define DCR_RVA_SetFixedDeltaTime        0x049dc3cu
static const uint32_t DCR_GUARD_SetFixedDeltaTime[4] = { 0xe24dd004u, 0xee011a10u, 0xed9f2a13u, 0xeeb20a04u };

/* TimeManager field layout (Unity 2018.4.27f1), read off the getters. */
#define DCR_TM_FIELD_FIXEDDELTA         0x38
#define DCR_TM_FIELD_MAXPARTICLEDELTA   0xf4
#define DCR_TM_FIELD_TIMESCALE          0xec
#define DCR_TM_FIELD_FRAMECOUNT         0xb8

/* ===== TIME: 11 Time icall bindings ===== */
static const DcrSite DCR_TIME_SITES[] = {
  { "get_time", 0x06e7e14u, { 0xe92d4800u, 0xebf6d875u, 0xedd00b20u, 0xeeb70be0u } },  /* field +0x80 */
  { "get_deltaTime", 0x06e7e4cu, { 0xe92d4800u, 0xebf6d867u, 0xe5900098u, 0xe8bd8800u } },  /* field +0x98 */
  { "get_unscaledTime", 0x06e7e74u, { 0xe92d4800u, 0xebf6d85du, 0xedd00b24u, 0xeeb70be0u } },  /* field +0x90 */
  { "get_unscaledDeltaTime", 0x06e7ea4u, { 0xe92d4800u, 0xebf6d851u, 0xe590009cu, 0xe8bd8800u } },  /* field +0x9c */
  { "get_fixedDeltaTime", 0x06e7ec4u, { 0xe92d4800u, 0xebf6d849u, 0xe5900038u, 0xe8bd8800u } },  /* field +0x38 */
  { "set_fixedDeltaTime", 0x06e7ed4u, { 0xe92d4010u, 0xe1a04000u, 0xebf6d844u, 0xe1a01004u } },  /* tail-calls SetFixedDeltaTime */
  { "get_maximumParticleDeltaTime", 0x06e7f24u, { 0xe92d4800u, 0xebf6d831u, 0xe59000f4u, 0xe8bd8800u } },  /* field +0xf4 */
  { "get_timeScale", 0x06e7f4cu, { 0xe92d4800u, 0xebf6d827u, 0xe59000ecu, 0xe8bd8800u } },  /* field +0xec */
  { "set_timeScale", 0x06e7f5cu, { 0xe92d4010u, 0xe1a04000u, 0xebf6d822u, 0xe1a01004u } },  /* tail-calls SetTimeScale */
  { "get_frameCount", 0x06e7f74u, { 0xe92d4800u, 0xebf6d81du, 0xe59000b8u, 0xe8bd8800u } },  /* field +0xb8 */
  { "get_realtimeSinceStartup", 0x06e7f94u, { 0xe92d4800u, 0xebf6d815u, 0xebf6d7bbu, 0xec410b30u } },  /* calls GetRealtimeSinceStartup */
};

/* ===== VSYNC ("swappy"): pumped, Choreographer patched to ret ===== */
#define DCR_RVA_WaitVSync                0x06a12dcu
static const uint32_t DCR_GUARD_WaitVSync[4] = { 0xe92d4070u, 0xe1a04000u, 0xe59f0048u, 0xe08f0000u };
#define DCR_VSYNC_MUTEX                  0x116ffc8u
#define DCR_VSYNC_COND                   0x116ffccu
#define DCR_VSYNC_COUNTER                0x116ffd0u   /* int32 */
#define DCR_RVA_ChoreographerEnableVSync 0x06a14fcu
static const uint32_t DCR_GUARD_ChoreographerEnableVSync[4] = { 0xe92d4010u, 0xe24dd008u, 0xebffb739u, 0xe3500010u };
#define DCR_RVA_ChoreographerStopVSync   0x06a15ecu
static const uint32_t DCR_GUARD_ChoreographerStopVSync[4] = { 0xe92d4010u, 0xe24dd008u, 0xebffb6fdu, 0xe3500010u };

#endif /* DCR_OFFSETS_H */
