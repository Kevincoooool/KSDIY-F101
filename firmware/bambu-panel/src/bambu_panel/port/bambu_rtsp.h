#pragma once
#include "esp_tls.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef bool (*bb_publish_fn)(const uint16_t *,unsigned,unsigned,bool *cancelled);
/* Single stream worker only. Slot stays unpublished until the callback. */
uint16_t *bb_begin_video_frame(unsigned w,unsigned h,bool *cancelled);
typedef struct bb_video bb_video_t;
bb_video_t *bb_video_create(bb_publish_fn publish);
void bb_video_destroy(bb_video_t *);
int bb_video_input(void *,const uint8_t *,size_t,bool);
const char *bb_rtsp_run(esp_tls_t *,const char *,const char *,bb_publish_fn);

/* Single camera worker. Feed one complete Annex B access unit at a time.
 * 1 submitted, 0 wait for a self-contained keyframe, -1 rejected/stopped.
 * No ownership transfer. Release the session with bb_video_destroy(). */
bb_video_t *bb_keyframe_open(bb_publish_fn publish, bool birdseye);
int bb_keyframe_push(bb_video_t *video, const uint8_t *au, size_t n);
bool bb_r8_cancelled(void);
const char *bb_r8_run(esp_tls_t *,const char *,const char *,bb_publish_fn,bool birdseye);
