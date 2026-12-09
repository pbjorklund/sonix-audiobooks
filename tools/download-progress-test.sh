#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf -- "$WORK"' EXIT
cd "$ROOT/sonix-player"
# Reuse the LVGL objects from the host build, with a display that needs no SDL window.
mapfile -d '' -t lvgl_objects < <(find build_host/lvgl -name '*.o' -print0)
read -r -a libs <<<"$(pkg-config --libs sdl2 freetype2)"
gcc -O1 -g -DHOST_BUILD=1 -I. -Ilvgl -DLV_CONF_INCLUDE_SIMPLE=1 \
    "$ROOT/tools/download-progress-test.c" src/gui/shell/download_progress.c src/gui/shell/animpark.c \
    "${lvgl_objects[@]}" "${libs[@]}" -lpthread -lm -ldl -o "$WORK/test"
"$WORK/test"
