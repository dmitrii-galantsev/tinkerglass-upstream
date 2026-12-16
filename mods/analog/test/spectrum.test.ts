// Frequency-sorted live spectrum table, seqlocked mmap IPC, and scan_live recovery unit tests.
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const MOD = resolve(DIR, "..");
const BIN = tmpDir("tg-analog-spectrum-");

const SCAN_LIVE_TEST_SRC = `
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "view/scan.c"

static int g_tunes, g_fail_after_tunes, g_radio_opens;
static radio_frame_t g_frame;
int radio_open(void) { g_radio_opens++; return 0; }
void radio_close(void) {}
void radio_gain(int db) { (void)db; }
int radio_tune(int mhz) { (void)mhz; g_tunes++; return 0; }
int radio_start(int ants, uint32_t flags) { (void)ants; (void)flags; return 0; }
void radio_stop(void) {}
radio_frame_t *radio_next(int ms) {
  (void)ms;
  if (g_fail_after_tunes > 0 && g_tunes > g_fail_after_tunes) return NULL;
  g_frame.u.h.n = 256;
  g_frame.u.h.peak = 200;
  return &g_frame;
}
void radio_done(void) {}
void fm_cvbs_init(fm_cvbs_demod_t *d, uint32_t rate, int m) { (void)d; (void)rate; (void)m; }
int fm_cvbs_skip(fm_cvbs_demod_t *d, uint32_t n) { (void)d; (void)n; return 0; }
int fm_cvbs_process_phase8(fm_cvbs_demod_t *d, const uint8_t *p, uint32_t n) { (void)d; (void)p; (void)n; return 0; }

int main(void) {
  char root[] = "/tmp/tg-scanlive-XXXXXX";
  if (!mkdtemp(root)) return 1;
  char status[256], run[256];
  snprintf(status, sizeof status, "%s/analog.status", root);

  /* 1. Unwritable run root -> returns -3 (SCAN_NO_IPC) without opening radio */
  setenv("TG_RUN_ROOT", "/nonexistent/readonly/path", 1);
  volatile int stop = 0;
  int r = scan_live(status, 1, 0xaaaaull, &stop);
  if (r != -3 || g_radio_opens != 0) { printf("FAIL no-ipc: r=%d opens=%d\\n", r, g_radio_opens); return 1; }

  /* 2. Sweep 1 succeeds (writes state=live, sweeps=1), sweep 2 goes deaf -> returns -2 (SCAN_DEAF) and keeps sweeps=1 */
  snprintf(run, sizeof run, "%s/run", root);
  mkdir(run, 0755);
  setenv("TG_RUN_ROOT", run, 1);
  g_tunes = 0;
  g_fail_after_tunes = 33; /* 33 deduplicated tunes in sweep 1 succeed; sweep 2 fails every tune */
  r = scan_live(status, 1, 0xbbbbull, &stop);
  if (r != -2) { printf("FAIL later-deaf: expected -2, got %d\\n", r); return 1; }

  /* Verify status announced state=live and sweeps stayed at 1 */
  char sbuf[128] = { 0 };
  FILE *f = fopen(status, "r");
  if (!f || fread(sbuf, 1, sizeof sbuf - 1, f) == 0) { printf("FAIL status missing\\n"); return 1; }
  fclose(f);
  if (strncmp(sbuf, "state=live\\n", 11) != 0) { printf("FAIL status=%s\\n", sbuf); return 1; }

  analog_spec_reader_t rd;
  analog_spec_t snap = { 0 };
  analog_spec_reader_init(&rd, NULL);
  if (!analog_spec_read(&rd, &snap) || snap.sweeps != 1 || snap.req_id != 0xbbbbull) {
    printf("FAIL snap sweeps=%u req=%llx\\n", snap.sweeps, (unsigned long long)snap.req_id);
    return 1;
  }
  analog_spec_reader_close(&rd);
  char cmd[300];
  snprintf(cmd, sizeof cmd, "rm -rf %s", root);
  (void)system(cmd);
  return 0;
}
`;

before(() => {
  execFileSync("cc", [
    "-O1", "-Wall", "-Wextra", "-std=gnu11", "-D_GNU_SOURCE",
    "-I", join(DIR, "../../../device/sdk"),
    "-o", join(BIN, "spectrum_test"), join(DIR, "spectrum_test.c"),
  ], { stdio: "inherit" });
  const slC = join(BIN, "scan_live_test.c");
  writeFileSync(slC, SCAN_LIVE_TEST_SRC);
  execFileSync("cc", [
    "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-std=gnu11", "-D_GNU_SOURCE",
    "-I", join(DIR, "../../../device/sdk"), "-I", MOD, "-I", join(MOD, "view"),
    "-o", join(BIN, "scan_live_test"), slC, "-lm",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("spectrum table is sorted by frequency, skips untunable channels, finds cleanest, and preserves seq across reopens", () => {
  const r = spawnSync(join(BIN, "spectrum_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});

test("scan_live returns SCAN_NO_IPC on unwritable snapshot and SCAN_DEAF if a later sweep measures nothing", () => {
  const r = spawnSync(join(BIN, "scan_live_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `scan_live_test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
