// Frequency-sorted live spectrum table, RAM-only socket IPC, GAIN_STRONG frame-gain filtering,
// VTX cluster video verification, and scan_live recovery unit tests.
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
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "view/scan.c"

static int g_tunes, g_fail_after_tunes, g_radio_opens, g_cur_mhz;
static int g_gain_want, g_gain_actual, g_stale_frames_left;
static uint32_t g_epoch;
static int g_vtx_mhz;
static volatile int *g_stop_ptr;
static int g_stop_after_tunes;
static analog_spec_rx_t *g_close_rx_ptr;
static int g_close_rx_after_tunes;
static radio_frame_t g_frame;

int radio_open(void) { g_radio_opens++; g_gain_want = SCAN_GAIN; g_gain_actual = SCAN_GAIN; return 0; }
void radio_close(void) {}
void radio_gain(int db) {
  if (g_vtx_mhz && db == GAIN_STRONG && g_gain_actual != GAIN_STRONG) {
    /* Simulate 25 frames still captured at SCAN_GAIN before GAIN_STRONG reaches the samples */
    g_stale_frames_left = 25;
  } else {
    g_gain_actual = db;
  }
  g_gain_want = db;
}
void radio_gain_again(int db) {
  g_gain_want = db;
  g_gain_actual = db;
  g_epoch++;
}
int radio_tune(int mhz) {
  g_cur_mhz = mhz;
  g_gain_actual = g_gain_want;
  g_stale_frames_left = 0;
  g_tunes++;
  if (g_stop_ptr && g_stop_after_tunes > 0 && g_tunes > g_stop_after_tunes) *g_stop_ptr = 1;
  if (g_close_rx_ptr && g_close_rx_after_tunes > 0 && g_tunes == g_close_rx_after_tunes) {
    analog_spec_rx_close(g_close_rx_ptr);
    g_close_rx_ptr = NULL;
  }
  return 0;
}
int radio_start(int ants, uint32_t flags) { (void)ants; (void)flags; return 0; }
void radio_stop(void) {}

radio_frame_t *radio_next(int ms) {
  (void)ms;
  if (g_fail_after_tunes > 0 && g_tunes > g_fail_after_tunes) return NULL;
  if (g_stale_frames_left > 0) {
    g_stale_frames_left--;
    if (g_stale_frames_left == 0) { g_gain_actual = g_gain_want; g_epoch++; }
  }
  g_frame.gain = g_gain_actual;
  g_frame.gain_epoch = g_epoch;
  g_frame.u.h.n = 256;
  g_frame.u.h.lost = 0;
  if (g_vtx_mhz) {
    const int d = abs(g_cur_mhz - g_vtx_mhz);
    if (d <= 5) {
      /* Strong VTX seen across 10 MHz (F6 5840, R6 5843, A2 5845, B7 5847).
       * At SCAN_GAIN (+10): clips at 2047. At GAIN_STRONG (-20): true -30..-32 dBm. */
      if (g_gain_actual >= 0) g_frame.u.h.peak = 2047;
      else g_frame.u.h.peak = (uint16_t)(d == 0 ? 205 : 162);
    } else {
      g_frame.u.h.peak = 12; /* ~-85 dBm noise floor at SCAN_GAIN */
    }
  } else {
    g_frame.u.h.peak = 200;
  }
  return &g_frame;
}
void radio_done(void) {}

void fm_cvbs_init(fm_cvbs_demod_t *d, uint32_t rate, int m) { (void)d; (void)rate; (void)m; }
int fm_cvbs_skip(fm_cvbs_demod_t *d, uint32_t n) { (void)d; (void)n; return 0; }
int fm_cvbs_process_phase8(fm_cvbs_demod_t *d, const uint8_t *p, uint32_t n) {
  (void)p; (void)n;
  if (g_vtx_mhz && abs(g_cur_mhz - g_vtx_mhz) <= 5) {
    /* Return enough hsyncs and exact carrier offset pointing to g_vtx_mhz */
    d->hsync_count = 720;
    const double mhz_per = RADIO_RATE / 1e6 / (2 * M_PI);
    const double want_off = (double)(g_vtx_mhz - g_cur_mhz);
    d->sync_h_ema = 0.0;
    d->sy_sync = ((want_off + MIDDLE_MHZ) / mhz_per) * 2097152.0;
  }
  return 0;
}

int main(void) {
  char root[] = "/tmp/tg-scanlive-XXXXXX";
  if (!mkdtemp(root)) return 1;
  char status[256], run[256], legacy[300];
  snprintf(status, sizeof status, "%s/analog.status", root);
  snprintf(run, sizeof run, "%s/run", root);
  mkdir(run, 0755);
  setenv("TG_RUN_ROOT", run, 1);

  /* 1. No bound receiver socket -> returns -3 (SCAN_NO_IPC) without opening radio */
  volatile int stop = 0;
  int r = scan_live(status, 1, 0xaaaaull, &stop);
  if (r != -3 || g_radio_opens != 0) { printf("FAIL no-ipc: r=%d opens=%d\\n", r, g_radio_opens); return 1; }

  /* 2. Sweep 1 succeeds over RAM socket (no spectrum.live created on disk!), sweep 2 goes deaf -> SCAN_DEAF */
  analog_spec_rx_t rx;
  if (analog_spec_rx_open(&rx, NULL, 0xbbbbull) < 0) { printf("FAIL rx open\\n"); return 1; }
  g_tunes = 0;
  g_vtx_mhz = 0;
  g_fail_after_tunes = 34; /* 34 deduplicated tunes in sweep 1 succeed; sweep 2 fails every tune */
  r = scan_live(status, 1, 0xbbbbull, &stop);
  if (r != -2) { printf("FAIL later-deaf: expected -2, got %d\\n", r); return 1; }

  /* Verify no spectrum.live file was written to TG_RUN_ROOT */
  snprintf(legacy, sizeof legacy, "%s/analog/spectrum.live", run);
  struct stat st;
  if (stat(legacy, &st) == 0) { printf("FAIL legacy spectrum.live should not exist\\n"); return 1; }

  char sbuf[128] = { 0 };
  FILE *f = fopen(status, "r");
  if (!f || fread(sbuf, 1, sizeof sbuf - 1, f) == 0) { printf("FAIL status missing\\n"); return 1; }
  fclose(f);
  if (strncmp(sbuf, "state=live\\n", 11) != 0) { printf("FAIL status=%s\\n", sbuf); return 1; }

  analog_spec_t snap = { 0 };
  if (!analog_spec_rx_read(&rx, &snap) || snap.sweeps != 1 || snap.req_id != 0xbbbbull) {
    printf("FAIL snap sweeps=%u req=%llx\\n", snap.sweeps, (unsigned long long)snap.req_id);
    return 1;
  }
  analog_spec_rx_close(&rx);

  /* 3. Strong VTX on R6 (5843) with 25 stale clipped SCAN_GAIN frames during GAIN_STRONG switch:
   *    - Must skip stale frames (no clipped -10/-11 dBm readings!)
   *    - Must verify video on the strongest cluster and pin hit[] to R6 (5843) only
   *    - Cleanest channel must stay > 20 MHz away from 5843 */
  if (analog_spec_rx_open(&rx, NULL, 0xccccull) < 0) { printf("FAIL rx3 open\\n"); return 1; }
  stop = 0;
  g_tunes = 0;
  g_fail_after_tunes = 0;
  g_vtx_mhz = 5843;
  g_stop_ptr = &stop;
  g_stop_after_tunes = 35; /* 34 sweep tunes + 1 video() check, then stop at start of sweep 2 */
  r = scan_live(status, 1, 0xccccull, &stop);
  g_stop_ptr = NULL;
  if (r != 0) { printf("FAIL vtx-sweep: expected 0, got %d\\n", r); return 1; }
  memset(&snap, 0, sizeof snap);
  if (!analog_spec_rx_read(&rx, &snap) || snap.sweeps != 1) {
    printf("FAIL vtx-snap sweeps=%u\\n", snap.sweeps);
    return 1;
  }
  analog_spec_rx_close(&rx);
  int r6_hit = 0, other_hits = 0;
  for (int i = 0; i < snap.count; i++) {
    if (snap.freq[i] == 5840 || snap.freq[i] == 5843 || snap.freq[i] == 5845 || snap.freq[i] == 5847) {
      if (snap.dbm[i] > -25 || snap.dbm[i] < -36) {
        printf("FAIL stale-gain leak on %u MHz: dbm=%d (expected -32..-30)\\n", snap.freq[i], snap.dbm[i]);
        return 1;
      }
    }
    if (snap.hit[i]) {
      if (snap.freq[i] == 5843) r6_hit = 1;
      else other_hits++;
    }
  }
  if (!r6_hit || other_hits != 0) {
    printf("FAIL video-hit pinning: r6_hit=%d other_hits=%d\\n", r6_hit, other_hits);
    return 1;
  }
  const int cl = spec_cleanest(&snap, -1);
  if (cl < 0 || abs((int)snap.freq[cl] - 5843) <= 20) {
    printf("FAIL cleanest too close to VTX: idx=%d freq=%u\\n", cl, cl >= 0 ? snap.freq[cl] : 0);
    return 1;
  }

  /* 4. Receiver closes socket mid-sweep -> scan_live exits cleanly with 0 (not SCAN_DEAF or SCAN_NO_IPC) */
  if (analog_spec_rx_open(&rx, NULL, 0xddddull) < 0) { printf("FAIL rx4 open\\n"); return 1; }
  stop = 0;
  g_tunes = 0;
  g_vtx_mhz = 0;
  g_close_rx_ptr = &rx;
  g_close_rx_after_tunes = 5;
  r = scan_live(status, 1, 0xddddull, &stop);
  g_close_rx_ptr = NULL;
  analog_spec_rx_close(&rx);
  if (r != 0 || g_tunes != 5) { printf("FAIL peer-gone: r=%d tunes=%d\\n", r, g_tunes); return 1; }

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

test("spectrum table, neighbor-aware cleanest with hysteresis, cluster midpoint, and RAM socket IPC", () => {
  const r = spawnSync(join(BIN, "spectrum_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});

test("scan_live uses RAM-only IPC, skips stale GAIN_STRONG frames, pins VTX video hit, and detects SCAN_DEAF", () => {
  const r = spawnSync(join(BIN, "scan_live_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `scan_live_test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
