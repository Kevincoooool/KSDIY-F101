#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cd "$1"
patch -p1 --fuzz=0 <"$here/r6.patch"
cp "$here"/{mjpeg.h,stream.inc} mihome_panel/port/
cp "$here/worker.inc" bambu_panel/bambu/src/
