#!/usr/bin/env bash
set -euo pipefail
src=${1:?Pass patched SDK src directory}/bambu_panel
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sed -n '/^static int unique_camera(/,/^}/p; /^void bambuddy_camera_target(/,/^}/p' "$src/bambu/src/bambuddy.c" > "$tmp/route.inc"
sed -n '/^bool bambu_preview_stalled(/,/^}/p' "$src/Common/bambu_preview.c" >> "$tmp/route.inc"
cc -Wall -Wextra -Werror -fsanitize=address,undefined -I"$tmp" "$(dirname "$0")/route.c" -o "$tmp/route"
"$tmp/route"
