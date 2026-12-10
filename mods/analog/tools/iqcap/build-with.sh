#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Builds cap4, hold and the receive hook they need from another commit's analog mod (README.md, "With another tree's hook").
#
#   ./build-with.sh <git commit> [OUTDIR]   -> OUTDIR/cap4, OUTDIR/hold, OUTDIR/radio_hook.bin   (default OUTDIR: <repo>/out/iqcap)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../../.." && pwd)"
[ -n "$1" ] || { echo "usage: $0 <git commit> [OUTDIR]" >&2; exit 2; }
REV="$(git -C "$ROOT" rev-parse --verify "$1^{commit}")"
OUT="${2:-$ROOT/out/iqcap}"
SRC="$OUT/src-${REV:0:8}"

rm -rf "$SRC" && mkdir -p "$SRC"
git -C "$ROOT" archive "$REV" mods/analog device/sdk | tar -x -C "$SRC"
IQCAP_SRC="$SRC" "$HERE/build.sh" "$OUT"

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
case "$(uname -s)" in Darwin) HOST=darwin-x86_64 ;; *) HOST=linux-x86_64 ;; esac
BIN="$NDK/toolchains/llvm/prebuilt/$HOST/bin"
H="$SRC/mods/analog/hook"
"$BIN/clang" --target=armv7em-none-eabi -mcpu=cortex-m7 -mthumb -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
  -std=gnu11 -Wall -Wextra -Werror -c -o "$OUT/radio_hook.o" "$H/hook.c"
"$BIN/ld.lld" -T "$H/hook.ld" -o "$OUT/radio_hook.elf" "$OUT/radio_hook.o"
"$BIN/llvm-objcopy" -O binary "$OUT/radio_hook.elf" "$OUT/radio_hook.bin"
rm -f "$OUT/radio_hook.o" "$OUT/radio_hook.elf"
size="$(wc -c < "$OUT/radio_hook.bin")"
[ "$size" -le 24576 ] || { echo "radio_hook.bin: $size bytes, 24576 at most" >&2; exit 1; }
echo "$REV" > "$OUT/REV"
echo "built $OUT/radio_hook.bin ($size bytes) from ${REV:0:8}"
sha256sum "$OUT/cap4" "$OUT/hold" "$OUT/imulog" "$OUT/radio_hook.bin"
