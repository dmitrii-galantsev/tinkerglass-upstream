// Tests that compile C for this machine. They run where the compiler (and, for device code, a
// Linux kernel) is here, and are reported as skipped elsewhere, with the reason. `./tg dev test`
// runs everything: natively where it can, else in the container of host/dev/Dockerfile.
//
//   import { linuxC } from "<path>/host/testing.ts";   // device code: Linux APIs
//   const { test, before, after } = linuxC;
//
// Skipped files keep `after` (cleanup of what the file made at import, e.g. its temp directory);
// `before`, `beforeEach` and `afterEach` don't run, and every test or suite is one skipped entry.
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, readdirSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path";
import * as node from "node:test";

/** A C compiler for this machine (`cc`). */
export const HAVE_CC = spawnSync("cc", ["--version"], { stdio: "ignore" }).status === 0;
/** Device code built for the host needs Linux (SOCK_SEQPACKET, prctl, linux/input.h, FIFOs, /proc). */
export const HAVE_LINUX_CC = HAVE_CC && process.platform === "linux";

/** Compile `src` into `bin` with cc and these flags; with TG_ASAN=1 also under ASan and UBSan, so
 *  that a read or write out of bounds aborts the program. Not by default: the ASan runtime of older
 *  compilers (gcc 12, the container's) crashes at random at start-up ("AddressSanitizer:DEADLYSIGNAL"
 *  without a report) on kernels that randomise mmap with 32 bits, as the CI runners do. */
export function ccSanitized(bin: string, src: string, flags: string[]): void {
  const asan = process.env.TG_ASAN === "1" ? ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] : [];
  execFileSync("cc", [...asan, ...flags, "-o", bin, src]);
}

type Gate = Pick<typeof node, "test" | "describe" | "before" | "after" | "beforeEach" | "afterEach">;

function gate(ok: boolean, why: string): Gate {
  if (ok) return node;
  const skip = `${why}; ./tg dev test runs it`;
  const skipped = ((name: string) => node.test(name, { skip }, () => {})) as unknown as typeof node.test;
  const none = (() => {}) as unknown as typeof node.before;
  return {
    test: skipped,
    describe: ((name: string) => node.describe(name, { skip }, () => {})) as unknown as typeof node.describe,
    before: none, beforeEach: none, afterEach: none,
    after: node.after,
  };
}

/** For tests of portable C: need a C compiler. */
export const hostC = gate(HAVE_CC, "needs a C compiler (cc)");
/** For tests of device code built for the host: need Linux and a C compiler. */
export const linuxC = gate(HAVE_LINUX_CC, "needs Linux and a C compiler (cc)");

/** The Android NDK's clang, for code built for the goggles in tests (null without an NDK). */
function ndkClang(): string | null {
  const dirs = [process.env.ANDROID_NDK_HOME, process.env.ANDROID_NDK_ROOT].filter((d): d is string => !!d);
  const base = join(homedir(), "Android/Sdk/ndk");
  if (existsSync(base)) dirs.push(...readdirSync(base).sort().reverse().map((v) => join(base, v)));
  for (const d of dirs) {
    const cc = join(d, "toolchains/llvm/prebuilt/linux-x86_64/bin/clang");
    if (existsSync(cc)) return cc;
  }
  return null;
}
const NDK_CLANG = process.platform === "linux" ? ndkClang() : null;
/** aarch64 code (the NEON paths) can be built static with the NDK and run here under qemu-aarch64. */
export const HAVE_ARM64 = !!NDK_CLANG && spawnSync("qemu-aarch64", ["--version"], { stdio: "ignore" }).status === 0;
/** Build `srcs` for the goggles' CPU as a static program (run it with runArm64). */
export function ccArm64(bin: string, srcs: string[], flags: string[]): void {
  execFileSync(NDK_CLANG!, ["--target=aarch64-linux-android29", "-static", "-mcpu=cortex-a55", ...flags, "-o", bin, ...srcs]);
}
export const arm64Cmd = "qemu-aarch64";
/** For tests of the goggles' NEON code: need the Android NDK and qemu-aarch64 (Linux). */
export const arm64C = gate(HAVE_ARM64, "needs the Android NDK and qemu-aarch64");
