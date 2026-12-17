#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Builds cap4, hold and cov4 for the goggles with the Android NDK, against the analog mod's radio code (mods/analog/view).
#
#   ./build.sh [OUTDIR]        -> OUTDIR/cap4, OUTDIR/hold, OUTDIR/cov4   (default OUTDIR: <repo>/out/iqcap)
#
# The NDK is found as ./tg finds it: ANDROID_NDK_HOME / ANDROID_NDK_LATEST_HOME / ANDROID_NDK_ROOT, else the newest
# version in ~/Android/Sdk/ndk or ~/Library/Android/sdk/ndk.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../../.." && pwd)"
OUT="${1:-$ROOT/out/iqcap}"
SRC="${IQCAP_SRC:-$ROOT}"

NDK=""
for c in "$ANDROID_NDK_HOME" "$ANDROID_NDK_LATEST_HOME" "$ANDROID_NDK_ROOT"; do
  if [ -n "$c" ] && [ -d "$c" ]; then NDK="$c"; break; fi
done
if [ -z "$NDK" ]; then
  for base in "$HOME/Android/Sdk/ndk" "$HOME/Library/Android/sdk/ndk"; do
    [ -d "$base" ] || continue
    v="$(ls "$base" | grep -E '^[0-9]+\.' | sort -V | tail -n 1)"
    if [ -n "$v" ]; then NDK="$base/$v"; break; fi
  done
fi
[ -n "$NDK" ] || { echo "Android NDK not found (set ANDROID_NDK_HOME)" >&2; exit 1; }
case "$(uname -s)" in Darwin) HOST=darwin-x86_64 ;; *) HOST=linux-x86_64 ;; esac
BIN="$NDK/toolchains/llvm/prebuilt/$HOST/bin"
CC=("$BIN/clang" --target=aarch64-linux-android28)
CFLAGS=(-O2 -Wall -Wextra -Wno-unused-parameter -std=gnu11 -fPIE -pie
        -I"$SRC/mods/analog/view" -I"$SRC/mods/analog/gen" -I"$SRC/device/sdk")

mkdir -p "$OUT"
"${CC[@]}" "${CFLAGS[@]}" -o "$OUT/cap4" "$HERE/cap4.c" "$HERE/radio_dump.c" -lm
"${CC[@]}" "${CFLAGS[@]}" -o "$OUT/hold" "$HERE/hold.c"
"${CC[@]}" "${CFLAGS[@]}" -o "$OUT/cov4" "$HERE/cov4.c" "$HERE/radio_dump.c" -lm
"$BIN/llvm-strip" --strip-all "$OUT/cap4" "$OUT/hold" "$OUT/cov4"
echo "built $OUT/cap4 $OUT/hold $OUT/cov4"
