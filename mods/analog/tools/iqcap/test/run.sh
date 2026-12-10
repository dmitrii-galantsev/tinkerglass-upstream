#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Host tests of cov4: test/cov4_test.c natively, under qemu-aarch64 (NEON with and without dotprod) when there is one,
# run-cov4.sh against fakes, and cov4.py (PYTHON: an interpreter with numpy and scipy) on a synthetic run.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${TMPDIR:-/tmp}/cov4-test-$$"
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT
cc -O2 -Wall -Wextra -Werror -std=gnu11 -o "$OUT/t" "$HERE/cov4_test.c" -lm
"$OUT/t"
NDK="${ANDROID_NDK_HOME:-$(ls -d "$HOME"/Android/Sdk/ndk/* 2>/dev/null | sort -V | tail -n 1)}"
if command -v qemu-aarch64 >/dev/null && [ -d "$NDK" ]; then
  "$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang" --target=aarch64-linux-android29 -O2 -Wall -Wextra -Werror \
    -std=gnu11 -static -o "$OUT/ta" "$HERE/cov4_test.c" -lm
  for cpu in cortex-a55 cortex-a53; do echo "qemu $cpu:"; qemu-aarch64 -cpu $cpu "$OUT/ta" | tail -n 3; done
else
  echo "no qemu-aarch64 or NDK: NEON paths not tested"
fi
"$HERE/run-cov4-test.sh"
"${PYTHON:-python3}" "$HERE/cov4_fit_test.py" "$OUT/t"
