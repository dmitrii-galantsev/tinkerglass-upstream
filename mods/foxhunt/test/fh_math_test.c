#include <stdio.h>
#include <string.h>
#include "../core/fh_cal.h"
#include "../core/fh_pat.h"
#include "../core/fh_range.h"
#include "../core/fh_ring.h"
#include "../core/fh_sh.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)

int main(void) {
    /* the tracker's conventions: yaw right, pitch up, roll right ear down; x forward, y right, z down */
    fh_r3 R = fh_ypr(FH_PI / 2, 0, 0);
    fh_v3 f = fh_rot(&R, fh_v(1, 0, 0));
    CHECK(fabs(f.y - 1) < 1e-9 && fabs(f.x) < 1e-9, "yaw 90 turns forward to the right: %.3f %.3f %.3f", f.x, f.y, f.z);
    R = fh_ypr(0, 30 * FH_PI / 180, 0);
    f = fh_rot(&R, fh_v(1, 0, 0));
    CHECK(f.z < -0.49 && f.z > -0.51, "pitch 30 looks up (z down is negative): %.3f", f.z);
    R = fh_ypr(0, 0, 30 * FH_PI / 180);
    fh_v3 r = fh_rot(&R, fh_v(0, 1, 0));
    CHECK(r.z > 0.49, "roll 30 drops the right side: %.3f", r.z);
    R = fh_ypr(1.1, -0.4, 0.3);
    fh_v3 v = fh_unrot(&R, fh_rot(&R, fh_v(0.3, -0.5, 0.8)));
    CHECK(fabs(v.x - 0.3) < 1e-9 && fabs(v.y + 0.5) < 1e-9 && fabs(v.z - 0.8) < 1e-9, "rot then unrot");
    const fh_v3 d = fh_dir(30 * FH_PI / 180, 20 * FH_PI / 180);
    CHECK(fabs(fh_az(d) - 30 * FH_PI / 180) < 1e-9 && fabs(fh_el(d) - 20 * FH_PI / 180) < 1e-9 && d.z < 0, "az and el round trip");

    /* spherical harmonics: orthonormal on the sphere (numeric integration) */
    double gram[FH_SH_N][FH_SH_N] = { { 0 } };
    const int na = 180, ne = 90;
    for (int ie = 0; ie < ne; ie++)
        for (int ia = 0; ia < na; ia++) {
            const double el = (ie + 0.5) * FH_PI / ne - FH_PI / 2, az = (ia + 0.5) * 2 * FH_PI / na, w = cos(el) * (FH_PI / ne) * (2 * FH_PI / na);
            double y[FH_SH_N];
            fh_sh_eval(fh_dir(az, el), y);
            for (int a = 0; a < FH_SH_N; a++) for (int b = 0; b < FH_SH_N; b++) gram[a][b] += w * y[a] * y[b];
        }
    double worst = 0;
    for (int a = 0; a < FH_SH_N; a++) for (int b = 0; b < FH_SH_N; b++) worst = fmax(worst, fabs(gram[a][b] - (a == b)));
    CHECK(worst < 0.01, "spherical harmonics orthonormal to %.4f", worst);

    /* the day-one ring points at a source in a half-silent circle */
    fh_ring ring; fh_ring_init(&ring);
    for (int rep = 0; rep < 4; rep++)
        for (int deg = 0; deg < 360; deg += 2) {
            const fh_r3 Ry = fh_ypr(deg * FH_PI / 180, 0, 0);
            fh_ring_push(&ring, -60 + 8 * cos((deg - 100) * FH_PI / 180), &Ry);
        }
    const fh_ring_fix rf = fh_ring_estimate(&ring);
    CHECK(fabs(rf.az_deg - 100) < 5, "ring bearing %.1f, want 100", rf.az_deg);

    /* range: 1 dB is about 12 % of distance at n = 2 */
    fh_range_cfg c = fh_range_default();
    const fh_range a = fh_range_of(&c, -70, 0), b = fh_range_of(&c, -71, 0);
    CHECK(fabs(b.d_m / a.d_m - 1.122) < 0.01, "1 dB is %.3f of range", b.d_m / a.d_m);
    CHECK(!fh_range_of(&c, -70, 0).honest || fh_range_of(&c, -70, 0).factor <= 3, "an interval over 3 is never shown as a number");
    /* fh_m_*: close to libm, and the same bits everywhere: this hash came out on x86_64 (gcc) and aarch64 (NDK clang, under
     * qemu) alike, and changes when the build fuses multiply-adds */
    double worst_ulp[7] = { 0 };
    uint64_t h = 1469598103934665603ull;
    uint32_t seed = 1;
    for (int k = 0; k < 200000; k++) {
        double u[2];
        for (int j = 0; j < 2; j++) { seed = seed * 1664525u + 1013904223u; u[j] = seed / 4294967296.0; }
        const double x = -40 + 80 * u[0], y = -1 + 2 * u[1];
        const double got[7] = { fh_m_exp(x / 2), fh_m_log(ldexp(u[1] + 1.01, (int)x)), fh_m_sin(x), fh_m_cos(x), fh_m_atan2(y, u[0] - 0.5),
                                fh_m_acos(y), fh_m_log10(u[0] + 1e-6) };
        const double want[7] = { exp(x / 2), log(ldexp(u[1] + 1.01, (int)x)), sin(x), cos(x), atan2(y, u[0] - 0.5), acos(y), log10(u[0] + 1e-6) };
        for (int f = 0; f < 7; f++) {
            if (fabs(want[f]) > 1e-3) worst_ulp[f] = fmax(worst_ulp[f], fabs(got[f] - want[f]) / (nextafter(fabs(want[f]), INFINITY) - fabs(want[f])));
            uint64_t b;
            memcpy(&b, &got[f], sizeof b);
            for (int i = 0; i < 8; i++) { h ^= (b >> (8 * i)) & 0xff; h *= 1099511628211ull; }
        }
    }
    for (int f = 0; f < 7; f++) CHECK(worst_ulp[f] <= 8, "fh_m_* function %d is %.1f ulp from libm", f, worst_ulp[f]);
    CHECK(h == 0x5caee3ac7da5ccecull, "fh_m_* hash %016llx", (unsigned long long)h);
    puts(fails ? "fox hunt math: FAILED" : "fox hunt math: ok");
    return fails != 0;
}
