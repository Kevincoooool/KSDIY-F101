#!/usr/bin/env bash
set -euo pipefail
if [[ $# != 3 ]]; then
    echo "Usage: $0 SDK.tar.gz official-0421-AB1-USBFS.img NEW_OUTPUT_DIR" >&2
    exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
archive=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
test -f "$archive"
mkdir "$3"
out=$(cd "$3" && pwd)
python3 "$here/package.py" prepare "$out" "$2"
docker run --rm --network none --platform linux/amd64 \
    -v "$archive:/sdk.tar.gz:ro" -v "$here:/r5:ro" -v "$out:/output" \
    -v /work -e "F101_JOBS=${F101_JOBS:-8}" ksdiy-f101s3-build:24.04 bash -euc '
    tar -xzf /sdk.tar.gz -C /work
    cd /work/KSDIY-F101S3-WSL-SDK-v1.2
    patch -d sdk --fuzz=0 -p1 < /r5/sdk.patch
    panel=sdk/lichee/rtos/projects/f101s3/ksdiy_f101s3/src/bambu_panel
    cp /r5/camera_intermediates.h "$panel/port/"
    cp /r5/src/*.c "$panel/bambu/src/"
    cp /r5/src/*.h "$panel/bambu/include/"
    tr -d "\r" </output/layout.fex >sdk/board/f101s3/ksdiy_f101s3/configs/sys_partition_panel_nor.fex
    ./build.sh bambu_panel --out /output/sdk
    cd sdk
    export PATH=$PWD/tools/tool:$PATH
    cp -a out/f101s3/ksdiy_f101s3/image /tmp/image
    cd /tmp/image
    cp /output/u-boot.fex u-boot.fex
    dragon image.cfg sys_partition_for_dragon.fex > /output/dragon.log 2>&1
    mv rtos_freertos_f101s3_ksdiy_uart0_16Mnor.img /output/rtsp-r5.img
    '
python3 "$here/package.py" verify "$out" "$2"
