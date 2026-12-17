#!/usr/bin/env bash
set -euo pipefail
app="${1:?Pass patched SDK src/bambu_panel directory}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sed -n '/^static void stream_publish(/,/^}/p' "$app/bambu/src/worker.inc" > "$tmp/exchange.inc"
sed -n '/^bool bambuddy_camera_take(/,/^}/p' "$app/bambu/src/bambuddy.c" >> "$tmp/exchange.inc"
sed -n '/^bool r7_touch_busy(/,/^}/p' "$app/Common/bambu_preview.c" > "$tmp/touch.inc"
sed -n '/^static void timer_cb(/,/^}/p' "$app/Pages/Job/Job.c" >> "$tmp/touch.inc"
sed -n '/^        if (capacity < len) {/,/^        misses = 0;/p' "$app/../mihome_panel/port/stream.inc" > "$tmp/reserve.inc"
sed -n '/^#define JPEG_DMA_BYTES/,/^};/p; /^    size_t vbv=/,/^    memcpy(bitstream/p' "$app/port/app_jpeg_f101.c" > "$tmp/dma.inc"
cc -Wall -Wextra -Werror -fsanitize=address,undefined -I"$tmp" -I"$app/port" "$(dirname "$0")/check.c" -o "$tmp/check"
"$tmp/check"
