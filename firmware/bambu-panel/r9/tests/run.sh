#!/usr/bin/env bash
set -euo pipefail
src=${1:?Pass staged src directory}/bambu_panel/bambu/src
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sed -n '/^bool bambuddy_camera_take(/,/^}/p' "$src/bambuddy.c" > "$tmp/frames.inc"
sed -n '/^static bool stream_current_locked(/,/^}/p; /^static void stream_publish(/,/^}/p' "$src/worker.inc" >> "$tmp/frames.inc"
cc -Wall -Wextra -Werror -fsanitize=address,undefined -I"$tmp" "$(dirname "$0")/frames.c" -o "$tmp/frames"
"$tmp/frames"
sed -n '/^static bool convert(/,/^}/p' "$src/panel_video.c" > "$tmp/convert.inc"
cc -Wall -Wextra -Werror -fsanitize=address,undefined -I"$tmp" -I"$src/../include" \
  -I"$src/../../port" "$(dirname "$0")/tiles.c" -o "$tmp/tiles"
"$tmp/tiles"
cc -Wall -Wextra -Werror -fsanitize=address,undefined -I"$src/../include" \
  "$(dirname "$0")/job_name.c" "$src/bambu_status_stream.c" -o "$tmp/job_name"
"$tmp/job_name"
sed -n '/^static int receive(/,/^}/p' "$src/panel_video.c" > "$tmp/receive.inc"
cc -Wall -Wextra -Werror -fsanitize=address,undefined -I"$tmp" "$(dirname "$0")/receive.c" -o "$tmp/receive"
"$tmp/receive"
