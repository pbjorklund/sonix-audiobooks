#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf -- "$WORK"' EXIT
mkdir -p "$WORK/show" "$WORK/latest" "$WORK/auto" "$WORK/upgrade/.local"
cd "$ROOT/sonix-player"
gcc -O1 -g -DHOST_BUILD=1 -D_FILE_OFFSET_BITS=64 -I. -Ilvgl -DLV_CONF_INCLUDE_SIMPLE=1 \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$ROOT/tools/audiobookshelf-bulk-test.c" src/system/streaming/abs_episode_bulk.c src/system/streaming/abs_episode_auto.c \
    src/system/streaming/abs_download.c src/system/streaming/streamturn.c \
    src/system/core/pathlimits.c src/system/core/utils.c src/system/db/sqlite3_impl.c \
    -Wl,--gc-sections -lpthread -lm -ldl -o "$WORK/test"
"$WORK/test" "$WORK/show" show
"$WORK/test" "$WORK/latest" latest
"$WORK/test" "$WORK/auto" auto
"$WORK/test" "$WORK/upgrade" upgrade
