#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
flags=(-Wall -Wextra -Werror -fsanitize=address,undefined -g)
cc "${flags[@]}" parts.c -o "$tmp/parts"
"$tmp/parts"
# Exercise the actual scheduling and invalidation logic from the SDK diff.
sed -n '/^+static void camera_reset_locked(/,/^+}/p; /^+static void camera_step(/,/^ }/p' ../r6.patch |
    sed -e '/^-/d' -e 's/^[+ ]//' >"$tmp/camera.inc"
cc "${flags[@]}" -I"$tmp" worker.c -o "$tmp/worker"
"$tmp/worker"
