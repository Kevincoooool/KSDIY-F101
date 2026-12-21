#pragma once
#include <stdint.h>
#include <stdbool.h>
/* The front of the camera bank is reserved for RGB565. Only the dual
 * camera IDR layout can extend it into the idle JPEG/720p area. */
enum { BB_RGB_W = 800, BB_RGB_H = 480,
       BB_BASE_W = 512, BB_BASE_H = 324,
       BB_RGB_BYTES = 8 + 2 * BB_RGB_W * BB_RGB_H,
       BB_BASE_BYTES = 8 + 2 * BB_BASE_W * BB_BASE_H,
       BB_RGB_PREFIX = (BB_BASE_BYTES + 4095) & ~4095,
       BB_RGB_EXTRA = ((BB_RGB_BYTES + 4095) & ~4095) - BB_RGB_PREFIX };
extern uint8_t *bb_rgb_slot;
bool bb_snapshot_layout(bool enabled, bool native);
void bb_rgb_release(void);
/* Called under the LVGL lock before replacing a frame of a different size. */
void bb_rgb_prepare(unsigned w, unsigned h);
