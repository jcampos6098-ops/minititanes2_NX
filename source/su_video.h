#pragma once
#include <stdint.h>

/* Blocking Handheld.PlayFullScreenMovie API (unchanged semantics). */
void su_video_request(const char *file, int bg, int mode, int url, int64_t offset, int64_t length);
int su_video_pending(void);
void su_video_play(void *dpy, void *surf, void *ctx);

/* Audio mixer hooks (dcr_audio.c). */
int su_video_audio_active(void);
void su_video_mix(int16_t *out, int frames, int out_rate);

/* Non-blocking UnityEngine.Video.VideoPlayer API. */
int su_vp_start(const char *file);
void su_vp_stop(void);
int su_vp_is_playing(void);
int su_vp_tick(void); /* UnityMain: returns 1 once when natural EOF/failure occurs */
void su_vp_set_paused(int paused); /* HOME / sleep focus handling */
void su_vp_on_gl_clear(unsigned mask); /* GL thread: called right after r_glClear on FBO 0 */
void su_vp_on_before_swap(void); /* GL thread: fallback draw if no FBO-0 color clear + per-frame reset */
