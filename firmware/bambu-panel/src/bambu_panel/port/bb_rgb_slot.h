#pragma once
/* CPU-only copies, never aliased with Cedar reference surfaces. */
enum { BB_RGB_W = 256, BB_RGB_H = 144,
       BB_RGB_BYTES = 8 + 2 * BB_RGB_W * BB_RGB_H };
