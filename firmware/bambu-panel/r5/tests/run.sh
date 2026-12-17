#!/usr/bin/env bash
set -euo pipefail
archive=$(cd "$(dirname "${1:?Usage: run.sh SDK.tar.gz}")" && pwd)/$(basename "$1")
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sdk=KSDIY-F101S3-WSL-SDK-v1.2/sdk
panel=lichee/rtos/projects/f101s3/ksdiy_f101s3/src/bambu_panel
tls=lichee/rtos-components/thirdparty/network/mbedtls-2.16.0
files=("$sdk/$panel/port/bambu_jpeg_pixels.h" "$sdk/$tls/include" "$sdk/$tls/library")
while read -r path; do files+=("$sdk/$path"); done < <(sed -n 's|^--- a/||p' sdk.patch)
tar -xzf "$archive" -C "$tmp" "${files[@]}"
patch -d "$tmp/$sdk" -F 0 -p1 <sdk.patch
MBEDTLS_DIR="$tmp/$sdk/$tls"
app="$tmp/$sdk/$panel"
cc -g -Wall -Wextra -fsanitize=address,undefined -Isrc -I"$MBEDTLS_DIR/include" tests/mock.c src/panel_rtsp.c \
  "$MBEDTLS_DIR"/library/{md5,base64,platform_util}.c -o "$tmp/test"
"$tmp/test"
cc -Wall -Wextra -I"$app/bambu/include" tests/models.c "$app/bambu/src/bambu_model.c" -o "$tmp/models"
"$tmp/models"
sed -n '/^static bool convert(/,/^}/p' src/panel_video.c >"$tmp/convert.inc"
cc -g -Wall -Wextra -fsanitize=address,undefined -Isrc -I"$tmp" -I"$app/port" tests/tiles.c -o "$tmp/tiles"
"$tmp/tiles"
sed '/^#include/d; /^esp_err_t app_jpeg_dec_process(/,$d' "$app/port/app_jpeg_f101.c" >"$tmp/decoder.inc"
sed -n '/^    case CMD_SELECT:/,/^        break;/p' "$app/bambu/src/bambuddy.c" >"$tmp/select.inc"
sed -n '/^static void release_image(/,/^typedef bool (\*frame_reader_t)/{ /^typedef bool/d;p; }' "$app/Common/bambu_preview.c" >"$tmp/pages.inc"
cc -g -Wall -Wextra -fsanitize=address,undefined -I"$tmp" -I"$app/port" tests/handoff.c -o "$tmp/handoff"
"$tmp/handoff"
