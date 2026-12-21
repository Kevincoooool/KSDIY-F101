#pragma once
#include <stddef.h>
#include <stdint.h>
#include "panel_rtsp.h"

/* One video worker, one active keyframe. Use the existing preview staging
 * area exclusively, never concurrently with RTSP. Zero on a new session. */
typedef struct {
    uint32_t number, used;
    uint16_t count, received, trailer;
    uint16_t lengths[512];
} bb_framed_rx;

/* Authenticated TUTK framed datagram in, complete Annex B candidate in au.
 * Pass a positive length to bb_keyframe_push before reusing the buffer.
 * 0 = waiting/ignored, -1 = invalid packet or frame. No parity recovery. */
int bb_framed_receive(bb_framed_rx *rx, uint8_t au[AU_MAX],
                      const uint8_t *packet, size_t size);
