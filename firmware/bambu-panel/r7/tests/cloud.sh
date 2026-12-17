#!/usr/bin/env bash
set -euo pipefail
sdk=${1:?Pass SDK root with R7 cloud.patch applied}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sed -n '/^    if(pVconfig->bSecureosEn == 1)$/,/^    p->memops = pVconfig->memops;/p' "$sdk/lichee/rtos-components/aw/multimedia/libcedarc/vdecoder/vdecoder.c" > "$tmp/ops.inc"
cc -Wall -Wextra -Werror -fsanitize=address,undefined -I"$tmp" "$(dirname "$0")/adapter.c" -o "$tmp/adapter"
"$tmp/adapter"
video="$sdk/lichee/rtos/projects/f101s3/ksdiy_f101s3/src/bambu_panel/bambu/src/panel_video.c"
sed -n '/^enum { IDR_SCRATCH/,/^unsigned panel_tile_capacity/{ /^unsigned panel_tile_capacity/!p; }' "$video" > "$tmp/scratch.inc"
cc -Wall -Wextra -Werror -fsanitize=address,undefined -I"$tmp" "$(dirname "$0")/scratch.c" -o "$tmp/scratch"
"$tmp/scratch"
sed -n '/^static const void \*s_rgb;/,/^static esp_err_t stream_session/{ /^static esp_err_t stream_session/!p; }' "$(dirname "$video")/bambu_camera.c" > "$tmp/rgb.inc"
cc -Wall -Wextra -Werror -fsanitize=address,undefined -I"$tmp" "$(dirname "$0")/rgb.c" -o "$tmp/rgb"
"$tmp/rgb"
