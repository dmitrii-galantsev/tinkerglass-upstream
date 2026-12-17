// SPDX-License-Identifier: AGPL-3.0-or-later
/* Recorder, reader and fhlog. The recorder's source is included so the tests can set its limits and look at its state.
 * Build: cc -O2 -Wall -Wextra -Werror -std=gnu11 -I device/sdk -pthread -o fh_log_test \
 *          mods/foxhunt/test/fh_log_test.c mods/foxhunt/log/fh_logread.c
 * Run: ./fh_log_test [name...]   (add -fsanitize=address,undefined or -fsanitize=thread to the build) */
#define _GNU_SOURCE
#include <ctype.h>
#include <ftw.h>
#include <sys/wait.h>
#include "../log/fh_log.c"
#pragma GCC diagnostic ignored "-Wformat-truncation"
#define FHLOG_NO_MAIN
#include "../tools/fhlog.c"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { long long x_ = (long long)(a), y_ = (long long)(b); if (x_ != y_) { failures++; \
    printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __func__, __LINE__, #a, #b, x_, y_); } } while (0)

static char root[PATH_MAX];

static void msleep(int ms) { struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&ts, NULL); }

static int rm_cb(const char *p, const struct stat *st, int flag, struct FTW *f) {
    (void)st; (void)flag; (void)f;
    remove(p);
    return 0;
}
static void rmtree(const char *p) { nftw(p, rm_cb, 16, FTW_DEPTH | FTW_PHYS); }

static void tune_reset(void) {
    memset((void *)&fh_log_tune, 0, sizeof fh_log_tune);
    fh_log_tune.free_mb_override = 1000000;
}

static void fresh_dir(char *out, const char *name) {
    snprintf(out, PATH_MAX, "%s/%s", root, name);
    rmtree(out);
    mkdir(out, 0755);
}

static fh_log *open_log(const char *dir, int raw) {
    fh_log_opt o = { .dir = dir, .raw = raw };
    return fh_log_open(&o, "test-build", "test-fw");
}

static uint32_t xs(uint32_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

/* Synthetic payload of a valid shape; no byte is 0xf0, so a stray magic can only come from damage. */
static int gen(int type, uint32_t seed, uint8_t *b) {
    uint32_t s = seed * 2654435761u + (uint32_t)type * 40503u + 1;
    int len;
    switch (type) {
    case FH_REC_HDR: len = sizeof(fh_rec_hdr); break;
    case FH_REC_LVL: len = sizeof(fh_rec_lvl) + (int)(seed % 40 + 1) * (int)sizeof(fh_rec_lvl_s); break;
    case FH_REC_CHAN: len = sizeof(fh_rec_chan); break;
    case FH_REC_IMU: len = 1 + (int)(seed % FH_REC_IMU_MAX + 1) * (int)sizeof(fh_rec_imu_s); break;
    case FH_REC_BLK: len = 1 + (int)(seed % FH_REC_BLK_MAX + 1) * (int)sizeof(fh_rec_blk_s); break;
    case FH_REC_EST: len = sizeof(fh_rec_est); break;
    case FH_REC_POST: len = sizeof(fh_rec_post); break;
    case FH_REC_RING: len = sizeof(fh_rec_ring); break;
    case FH_REC_HUD: len = sizeof(fh_rec_hud); break;
    case FH_REC_KEY: len = sizeof(fh_rec_key); break;
    case FH_REC_MARK: len = sizeof(fh_rec_mark); break;
    case FH_REC_SYNC: len = sizeof(fh_rec_sync); break;
    case FH_REC_SRC: len = sizeof(fh_rec_src); break;
    case FH_REC_SVC: len = sizeof(fh_rec_svc); break;
    case FH_REC_PH: len = sizeof(fh_rec_ph); break;
    case FH_REC_STAT: len = sizeof(fh_rec_stat); break;
    default: len = (int)(seed % 150 + 20); break;
    }
    for (int i = 0; i < len; i++) {
        b[i] = (uint8_t)xs(&s);
        if (b[i] == FH_REC_MAGIC0) b[i] = 0xf1;
    }
    if (type == FH_REC_LVL) {
        uint16_t n = (uint16_t)(seed % 40 + 1);
        memcpy(b + offsetof(fh_rec_lvl, n), &n, sizeof n);
    } else if (type == FH_REC_IMU) {
        b[0] = (uint8_t)(seed % FH_REC_IMU_MAX + 1);
    } else if (type == FH_REC_BLK) {
        b[0] = (uint8_t)(seed % FH_REC_BLK_MAX + 1);
    } else if (type == FH_REC_CFG || type == FH_REC_CAL || type == FH_REC_TXT) {
        for (int i = 0; i < len; i++) b[i] = (uint8_t)('a' + b[i] % 26);
        if (len > 8) b[7] = '=';
        if (len > 16) b[15] = '\n';
    } else if (type == FH_REC_MARK) {
        uint16_t n = (uint16_t)(seed % 50 + 1);
        memcpy(b, &n, sizeof n);
    }
    return len;
}

typedef struct { int type, flags, len; uint64_t t; uint8_t *p; } rcopy;
typedef struct { rcopy *r; int n; uint64_t skipped; } rlist;

static rlist read_all(const char *dir) {
    rlist l = { NULL, 0, 0 };
    fh_logread *rd = fh_logread_open(dir);
    if (!rd) return l;
    int cap = 0;
    fh_rec rec;
    while (fh_logread_next(rd, &rec)) {
        if (l.n == cap) {
            cap = cap ? cap * 2 : 64;
            l.r = realloc(l.r, (size_t)cap * sizeof *l.r);
        }
        l.r[l.n] = (rcopy){ rec.type, rec.flags, rec.len, rec.t_us, malloc((size_t)rec.len + 1) };
        memcpy(l.r[l.n].p, rec.payload, (size_t)rec.len);
        l.n++;
    }
    l.skipped = fh_logread_skipped(rd);
    fh_logread_close(rd);
    return l;
}
static void rlist_free(rlist *l) {
    for (int i = 0; i < l->n; i++) free(l->r[i].p);
    free(l->r);
    l->r = NULL;
    l->n = 0;
}

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) { *n = 0; return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)sz + 1);
    *n = fread(b, 1, (size_t)sz, f);
    fclose(f);
    return b;
}

static void spit(const char *path, const uint8_t *b, size_t n) {
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(b, 1, n, f);
        fclose(f);
    }
}

static long file_size(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

static void sess_path(const fh_log *l, const char *name, char *out) { snprintf(out, PATH_MAX + 80, "%s/%s", fh_log_session_dir(l), name); }

/* Writes `count` mixed records with fixed times into a fresh session; returns the session dir copy. */
static void make_session(const char *dir, int count, char *sdir_out) {
    tune_reset();
    fh_log *l = open_log(dir, 0);
    uint8_t b[8192];
    static const int types[] = { FH_REC_LVL, FH_REC_IMU, FH_REC_BLK, FH_REC_EST, FH_REC_CHAN, FH_REC_MARK, FH_REC_TXT,
                                 FH_REC_HUD, FH_REC_KEY, FH_REC_RING, FH_REC_SYNC, FH_REC_CFG, FH_REC_SVC, FH_REC_STAT };
    for (int i = 0; i < count; i++) {
        int type = types[i % (int)(sizeof types / sizeof *types)];
        int len = gen(type, (uint32_t)i + 7, b);
        fh_log_put_at(l, type, 1000 + (uint64_t)i * 10, b, len);
    }
    snprintf(sdir_out, PATH_MAX, "%s", fh_log_session_dir(l));
    fh_log_close(l);
}

static void t_open_fail(void) {
    char d[PATH_MAX], p[PATH_MAX + 20];
    tune_reset();
    fresh_dir(d, "openfail");
    snprintf(p, sizeof p, "%s/afile", d);
    spit(p, (const uint8_t *)"x", 1);
    char under[PATH_MAX + 40];
    snprintf(under, sizeof under, "%s/sub", p);
    CHECK(open_log(under, 0) == NULL);
    CHECK(open_log("", 0) == NULL);
    fh_log_opt none = { .dir = NULL };
    CHECK(fh_log_open(&none, "b", "f") == NULL);
    CHECK(fh_log_open(NULL, "b", "f") == NULL);
    if (geteuid() != 0) {
        char ro[PATH_MAX + 20];
        snprintf(ro, sizeof ro, "%s/ro", d);
        mkdir(ro, 0555);
        char below[PATH_MAX + 40];
        snprintf(below, sizeof below, "%s/x/y", ro);
        CHECK(open_log(below, 0) == NULL);
        CHECK(open_log(ro, 0) == NULL);
    }
    char nested[PATH_MAX + 40];
    snprintf(nested, sizeof nested, "%s/a/b/c", d);
    fh_log *l = open_log(nested, 0);
    CHECK(l != NULL);
    fh_log_close(l);
    fh_log_put(NULL, FH_REC_TXT, "x", 1);
    fh_log_raw(NULL, "x", 1);
    fh_log_flush(NULL);
    fh_log_close(NULL);
    uint64_t by;
    uint32_t dr[FH_REC_DROP_N];
    int lv = 5;
    fh_log_stats(NULL, &by, dr, &lv);
    CHECK_EQ(lv, 0);
    CHECK(fh_log_session_dir(NULL) == NULL);
    CHECK(fh_logread_open("/nonexistent/fh") == NULL);
}

static void t_roundtrip(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "roundtrip");
    fh_log *l = open_log(d, 0);
    CHECK(l != NULL);
    if (!l) return;
    char sdir[PATH_MAX];
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l));
    const char *base = strrchr(sdir, '/') + 1;
    CHECK(is_session_name(base));
    CHECK(!(isupper((unsigned char)base[0]) && base[4] == '_'));
    uint8_t in[FH_REC_TYPES][8192];
    int inlen[FH_REC_TYPES];
    for (int t = FH_REC_LVL; t < FH_REC_TYPES; t++) {
        inlen[t] = gen(t, (uint32_t)t * 31, in[t]);
        fh_log_put_at(l, t, 5000 + (uint64_t)t, in[t], inlen[t]);
    }
    uint8_t one = 9;
    fh_log_put_at(l, FH_REC_TXT, 9999, NULL, 0);
    fh_log_put_at(l, FH_REC_KEY, 10000, &one, 1);
    fh_log_put_at(l, FH_REC_KEY, 10001, &one, 0);
    fh_log_close(l);

    rlist r = read_all(sdir);
    CHECK_EQ(r.skipped, 0);
    CHECK_EQ(r.n, 1 + (FH_REC_TYPES - 2) + 3);
    if (r.n >= 1 + FH_REC_TYPES - 2) {
        CHECK_EQ(r.r[0].type, FH_REC_HDR);
        CHECK_EQ(r.r[0].len, sizeof(fh_rec_hdr));
        fh_rec_hdr h;
        memcpy(&h, r.r[0].p, sizeof h);
        CHECK_EQ(h.fmt, FH_REC_FMT);
        CHECK_EQ(h.chunk, 0);
        CHECK(!strcmp(h.session, base));
        CHECK(!strcmp(h.build, "test-build"));
        CHECK(!strcmp(h.mod, "foxhunt"));
        CHECK(!strcmp(h.fw, "test-fw"));
        CHECK(h.realtime_ns > 1000000000ull * 1700000000ull);
        CHECK(h.mono_ns > 0 && h.boot_ns > 0);
        for (int t = FH_REC_LVL; t < FH_REC_TYPES; t++) {
            rcopy *c = &r.r[t - 1];
            CHECK_EQ(c->type, t);
            CHECK_EQ(c->flags, 0);
            CHECK_EQ(c->t, 5000 + t);
            CHECK_EQ(c->len, inlen[t]);
            CHECK(c->len == inlen[t] && !memcmp(c->p, in[t], (size_t)inlen[t]));
        }
        CHECK_EQ(r.r[FH_REC_TYPES - 1].len, 0);
        CHECK_EQ(r.r[FH_REC_TYPES].len, 1);
        CHECK_EQ(r.r[FH_REC_TYPES + 1].len, 0);
    }
    rlist_free(&r);

    char p[PATH_MAX + 80];
    snprintf(p, sizeof p, "%s/fh-000.fhl", sdir);
    CHECK(file_size(p) > 0);
    snprintf(p, sizeof p, "%s/meta.txt", sdir);
    size_t mn;
    uint8_t *meta = slurp(p, &mn);
    meta[mn] = 0;
    CHECK(strstr((char *)meta, "running=0") != NULL);
    CHECK(strstr((char *)meta, "end_utc=") != NULL);
    CHECK(strstr((char *)meta, "session=") != NULL);
    CHECK(strstr((char *)meta, "count.LVL=1") != NULL);
    CHECK(strstr((char *)meta, "channel_mhz=") != NULL);
    free(meta);
    snprintf(p, sizeof p, "%s/meta.txt.tmp", sdir);
    CHECK(access(p, F_OK) != 0);
    snprintf(p, sizeof p, "%s/raw-000.bin", sdir);
    CHECK(access(p, F_OK) != 0);
}

static void t_invalid_calls(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "invalid");
    fh_log *l = open_log(d, 0);
    static uint8_t b[FH_REC_PAYLOAD_MAX + 1];
    fh_log_put(l, 0, b, 4);
    fh_log_put(l, FH_REC_TYPES, b, 4);
    fh_log_put(l, FH_REC_TXT, b, FH_REC_PAYLOAD_MAX + 1);
    fh_log_put(l, FH_REC_TXT, b, -1);
    fh_log_put(l, FH_REC_TXT, NULL, 4);
    fh_log_put(l, FH_REC_TXT, b, FH_REC_PAYLOAD_MAX);
    fh_log_raw(l, b, 4);
    uint32_t dr[FH_REC_DROP_N];
    uint64_t by;
    int lv;
    fh_log_wait_idle(l);
    fh_log_stats(l, &by, dr, &lv);
    CHECK_EQ(dr[19], 5);
    CHECK_EQ(dr[0], 0);
    CHECK(by > FH_REC_PAYLOAD_MAX);
    char sdir[PATH_MAX];
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l));
    fh_log_close(l);
    rlist r = read_all(sdir);
    CHECK_EQ(r.n, 2);
    CHECK_EQ(r.skipped, 0);
    rlist_free(&r);
}

static void t_truncate(void) {
    char d[PATH_MAX], sdir[PATH_MAX], p[PATH_MAX + 80], q[PATH_MAX + 80];
    fresh_dir(d, "trunc");
    make_session(d, 36, sdir);
    snprintf(p, sizeof p, "%s/fh-000.fhl", sdir);
    size_t n;
    uint8_t *bytes = slurp(p, &n);
    rlist full = read_all(sdir);
    CHECK_EQ(full.n, 37);
    CHECK_EQ(full.skipped, 0);
    size_t *end = malloc(sizeof *end * (size_t)(full.n + 1));
    size_t acc = 0;
    for (int i = 0; i < full.n; i++) {
        acc += (size_t)full.r[i].len + FH_REC_HEAD + FH_REC_TAIL;
        end[i] = acc;
    }
    CHECK_EQ(acc, n);
    char d2[PATH_MAX];
    fresh_dir(d2, "trunc2");
    snprintf(q, sizeof q, "%s/fh-000.fhl", d2);
    int bad = 0;
    for (size_t cut = 0; cut <= n; cut++) {
        spit(q, bytes, cut);
        rlist r = read_all(d2);
        int k = 0;
        while (k < full.n && end[k] <= cut) k++;
        size_t last = k ? end[k - 1] : 0;
        int ok = r.n == k && r.skipped == cut - last;
        for (int i = 0; ok && i < k; i++)
            ok = r.r[i].type == full.r[i].type && r.r[i].len == full.r[i].len && r.r[i].t == full.r[i].t &&
                 !memcmp(r.r[i].p, full.r[i].p, (size_t)r.r[i].len);
        if (!ok && bad++ < 5) printf("  cut at %zu: %d records (want %d), skipped %llu (want %zu)\n", cut, r.n, k, U(r.skipped), cut - last);
        rlist_free(&r);
    }
    CHECK_EQ(bad, 0);
    free(end);
    free(bytes);
    rlist_free(&full);
}

static void t_damage(void) {
    char d[PATH_MAX], sdir[PATH_MAX], p[PATH_MAX + 80], q[PATH_MAX + 80];
    fresh_dir(d, "damage");
    make_session(d, 36, sdir);
    snprintf(p, sizeof p, "%s/fh-000.fhl", sdir);
    size_t n;
    uint8_t *bytes = slurp(p, &n);
    rlist full = read_all(sdir);
    size_t *start = malloc(sizeof *start * (size_t)(full.n + 1));
    size_t acc = 0;
    for (int i = 0; i < full.n; i++) {
        start[i] = acc;
        acc += (size_t)full.r[i].len + FH_REC_HEAD + FH_REC_TAIL;
    }
    start[full.n] = acc;
    char d2[PATH_MAX];
    fresh_dir(d2, "damage2");
    snprintf(q, sizeof q, "%s/fh-000.fhl", d2);
    uint8_t *w = malloc(n + 400);

    int bad = 0;
    for (size_t pos = 0; pos < n; pos++) {
        memcpy(w, bytes, n);
        w[pos] ^= 0xff;
        spit(q, w, n);
        rlist r = read_all(d2);
        int hit = 0;
        while (start[hit + 1] <= pos) hit++;
        size_t span = start[hit + 1] - start[hit];
        int ok = r.n == full.n - 1 && r.skipped == span;
        for (int i = 0, j = 0; ok && i < full.n; i++) {
            if (i == hit) continue;
            ok = r.r[j].type == full.r[i].type && r.r[j].len == full.r[i].len && !memcmp(r.r[j].p, full.r[i].p, (size_t)full.r[i].len);
            j++;
        }
        if (!ok && bad++ < 5) printf("  flip at %zu (record %d): %d records, skipped %llu (want %zu)\n", pos, hit, r.n, U(r.skipped), span);
        rlist_free(&r);
    }
    CHECK_EQ(bad, 0);

    bad = 0;
    for (size_t pos = 0; pos + 60 < n; pos += 17) {
        memcpy(w, bytes, n);
        memset(w + pos, 0, 60);
        spit(q, w, n);
        rlist r = read_all(d2);
        int expect = 0, j = 0, ok = 1;
        for (int i = 0; i < full.n; i++) {
            if (start[i + 1] <= pos || start[i] >= pos + 60) expect++;
        }
        ok = r.n == expect;
        for (int i = 0; ok && i < full.n; i++) {
            if (!(start[i + 1] <= pos || start[i] >= pos + 60)) continue;
            ok = r.r[j].type == full.r[i].type && !memcmp(r.r[j].p, full.r[i].p, (size_t)full.r[i].len);
            j++;
        }
        if (!ok && bad++ < 5) printf("  burst at %zu: %d records, want %d\n", pos, r.n, expect);
        rlist_free(&r);
    }
    CHECK_EQ(bad, 0);

    uint32_t s = 99;
    size_t o = 0;
    int gaps = 0;
    for (int i = 0; i < full.n; i++) {
        if (i % 9 == 4) {
            for (int k = 0; k < 37; k++) {
                uint8_t g = (uint8_t)xs(&s);
                w[o++] = g == FH_REC_MAGIC0 ? 0x11 : g;
            }
            gaps++;
        }
        size_t span = start[i + 1] - start[i];
        memcpy(w + o, bytes + start[i], span);
        o += span;
    }
    spit(q, w, o);
    rlist r = read_all(d2);
    CHECK_EQ(r.n, full.n);
    CHECK_EQ(r.skipped, 37 * gaps);
    rlist_free(&r);

    free(w);
    free(start);
    free(bytes);
    rlist_free(&full);
}

static void t_chunks(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "chunks");
    fh_log_tune.chunk_bytes = 2000;
    fh_log *l = open_log(d, 1);
    char sdir[PATH_MAX];
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l));
    uint8_t b[8192];
    int total = 100;
    for (int i = 0; i < total; i++) {
        int len = gen(FH_REC_TXT, (uint32_t)i, b);
        fh_log_put_at(l, FH_REC_TXT, (uint64_t)i, b, len);
    }
    uint8_t raw[5000];
    for (int i = 0; i < 5000; i++) raw[i] = (uint8_t)(i * 7 + 3);
    fh_log_raw(l, raw, 1234);
    fh_log_raw(l, raw + 1234, 3766);
    fh_log_close(l);

    int nchunks = 0;
    long sizes[64];
    for (int i = 0; i < 64; i++) {
        char p[PATH_MAX + 80];
        snprintf(p, sizeof p, "%s/fh-%03d.fhl", sdir, i);
        sizes[i] = file_size(p);
        if (sizes[i] < 0) break;
        nchunks++;
        CHECK(sizes[i] <= 2000);
    }
    CHECK(nchunks >= 4);
    rlist r = read_all(sdir);
    CHECK_EQ(r.skipped, 0);
    int texts = 0, hdrs = 0, expect_t = 0;
    for (int i = 0; i < r.n; i++) {
        if (r.r[i].type == FH_REC_HDR) {
            fh_rec_hdr h;
            memcpy(&h, r.r[i].p, sizeof h);
            CHECK_EQ(h.chunk, hdrs);
            hdrs++;
        } else {
            CHECK_EQ(r.r[i].t, expect_t);
            expect_t++;
            texts++;
        }
    }
    CHECK_EQ(hdrs, nchunks);
    CHECK_EQ(texts, total);
    CHECK_EQ(r.r[0].type, FH_REC_HDR);
    rlist_free(&r);

    char p[PATH_MAX + 80];
    long want[] = { 2000, 2000, 1000 };
    uint8_t cat[5000];
    size_t off = 0;
    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof p, "%s/raw-%03d.bin", sdir, i);
        size_t n;
        uint8_t *bytes = slurp(p, &n);
        CHECK_EQ(n, want[i]);
        if (off + n <= sizeof cat) memcpy(cat + off, bytes, n);
        off += n;
        free(bytes);
    }
    CHECK_EQ(off, 5000);
    CHECK(off == 5000 && !memcmp(cat, raw, 5000));
    snprintf(p, sizeof p, "%s/raw-003.bin", sdir);
    CHECK(access(p, F_OK) != 0);

    char out[PATH_MAX];
    fresh_dir(out, "chunks-out");
    snprintf(p, sizeof p, "%s/o.txt", out);
    FILE *f = fopen(p, "w+");
    char *argv[] = { "fhlog", "check", sdir };
    CHECK_EQ(fhlog_run(3, argv, f, stderr), 0);
    fclose(f);

    fresh_dir(d, "chunks-big");
    fh_log_tune.chunk_bytes = 1000;
    fh_log *l2 = open_log(d, 0);
    for (int i = 0; i < 4; i++) {
        int len = gen(FH_REC_POST, (uint32_t)i, b);
        fh_log_put_at(l2, FH_REC_POST, (uint64_t)i, b, len);
    }
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l2));
    fh_log_close(l2);
    r = read_all(sdir);
    CHECK_EQ(r.n, 4 + 4);
    CHECK_EQ(r.skipped, 0);
    snprintf(p, sizeof p, "%s/fh-003.fhl", sdir);
    CHECK(file_size(p) > 1000);
    snprintf(p, sizeof p, "%s/fh-004.fhl", sdir);
    CHECK(access(p, F_OK) != 0);
    rlist_free(&r);
}

typedef struct { int level; uint32_t counts[FH_REC_DROP_N]; } snap;

static void t_degrade(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "degrade");
    fh_log_tune.mb_bytes = 1000;
    fh_log_tune.statvfs_ms = 10;
    fh_log_opt o = { .dir = d, .raw = 1, .cap_session_mb = 200, .cap_raw_mb = 60, .cap_total_mb = 100000, .min_free_mb = 200 };
    fh_log *l = fh_log_open(&o, "b", "f");
    CHECK(l != NULL);
    if (!l) return;
    char sdir[PATH_MAX];
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l));
    static const int mix[] = { FH_REC_LVL, FH_REC_IMU, FH_REC_SYNC, FH_REC_MARK, FH_REC_POST, FH_REC_HUD, FH_REC_EST,
                               FH_REC_BLK, FH_REC_RING, FH_REC_STAT, FH_REC_TXT };
    uint8_t b[8192], rawb[3000];
    memset(rawb, 0x5a, sizeof rawb);
    int seen_level = 0, first_post_stop = -1, first_est_stop = -1, first_mark_stop = -1;
    int level_round[4] = { 0, -1, -1, -1 };
    long total_at_level[4] = { 0 };
    uint64_t raw_at_level1 = 0;
    for (int round = 0; round < 120; round++) {
        uint32_t before[FH_REC_DROP_N];
        memcpy(before, l->counts, sizeof before);
        int start_level = atomic_load(&l->level);
        fh_log_raw(l, rawb, sizeof rawb);
        for (size_t i = 0; i < sizeof mix / sizeof *mix; i++) {
            int len = gen(mix[i], (uint32_t)round, b);
            fh_log_put_at(l, mix[i], (uint64_t)round * 100 + i, b, len);
        }
        fh_log_wait_idle(l);
        int lv = atomic_load(&l->level);
        for (int t = 1; t < FH_REC_TYPES; t++) {
            if (t == FH_REC_HDR) continue;
            uint32_t added = l->counts[t] - before[t];
            int allowed = level_allows(start_level, t);
            if (!allowed && added) {
                CHECK(0 && "a refused type was written");
                printf("  round %d level %d type %s +%u\n", round, start_level, TYPE_NAME[t], added);
            }
        }
        if (start_level >= 2 && first_post_stop < 0) first_post_stop = round;
        if (start_level >= 3 && first_est_stop < 0) first_est_stop = round;
        if (lv > seen_level) {
            CHECK_EQ(lv, seen_level + 1);
            seen_level = lv;
            level_round[lv] = round;
            total_at_level[lv] = (long)l->total;
            if (lv == 1) raw_at_level1 = l->raw_bytes;
        }
        if (l->total + 200 > l->cap_sess && first_mark_stop < 0 && l->counts[FH_REC_MARK] == before[FH_REC_MARK] && round > 40)
            first_mark_stop = round;
        if (start_level == 1) CHECK(l->counts[FH_REC_POST] > before[FH_REC_POST] || l->total > 175000);
    }
    CHECK_EQ(seen_level, 3);
    CHECK(level_round[1] < level_round[2] && level_round[2] < level_round[3]);
    CHECK_EQ(raw_at_level1, 60000);
    CHECK(total_at_level[1] < 160000);
    CHECK(total_at_level[2] >= 180000 && total_at_level[2] < 200000);
    CHECK(total_at_level[3] >= 190000 && total_at_level[3] < 200000);
    CHECK(first_post_stop >= 0 && first_est_stop > first_post_stop);
    CHECK(l->total <= l->cap_sess);

    uint32_t dr[FH_REC_DROP_N];
    uint64_t by;
    int lv;
    fh_log_stats(l, &by, dr, &lv);
    CHECK_EQ(lv, 3);
    CHECK(dr[0] > 0);
    CHECK(dr[FH_REC_POST] > 0 && dr[FH_REC_HUD] > 0 && dr[FH_REC_EST] > 0 && dr[FH_REC_BLK] > 0);
    CHECK(by <= (uint64_t)l->cap_sess && by > (uint64_t)l->cap_sess / 100 * 95);
    fh_log_close(l);

    long sum = 0;
    for (int i = 0; i < 64; i++) {
        char p[PATH_MAX + 80];
        snprintf(p, sizeof p, "%s/fh-%03d.fhl", sdir, i);
        long s = file_size(p);
        if (s < 0) break;
        sum += s;
    }
    char p[PATH_MAX + 80];
    snprintf(p, sizeof p, "%s/raw-000.bin", sdir);
    CHECK_EQ(file_size(p), 60000);
    sum += 60000;
    CHECK(sum <= 200000);

    char *argv[] = { "fhlog", "check", sdir };
    FILE *f = tmpfile();
    CHECK_EQ(fhlog_run(3, argv, f, stderr), 0);
    fclose(f);
    (void)first_mark_stop;
}

static void wait_level(fh_log *l, int want) {
    for (int i = 0; i < 300 && atomic_load(&l->level) != want; i++) msleep(10);
}

static void t_free_space(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "free");
    fh_log_tune.statvfs_ms = 10;
    fh_log_opt o = { .dir = d, .raw = 1, .min_free_mb = 200 };
    fh_log *l = fh_log_open(&o, "b", "f");
    char sdir[PATH_MAX];
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l));
    CHECK_EQ(atomic_load(&l->level), 0);
    fh_log_tune.free_mb_override = 150;
    wait_level(l, 1);
    CHECK_EQ(atomic_load(&l->level), 1);
    uint8_t b[600];
    uint8_t raw[100] = { 1 };
    fh_log_raw(l, raw, 100);
    fh_log_put(l, FH_REC_POST, b, 20);
    fh_log_put(l, FH_REC_EST, b, 20);
    fh_log_tune.free_mb_override = 90;
    wait_level(l, 2);
    CHECK_EQ(atomic_load(&l->level), 2);
    fh_log_put(l, FH_REC_POST, b, 20);
    fh_log_put(l, FH_REC_HUD, b, 20);
    fh_log_put(l, FH_REC_RING, b, 20);
    fh_log_tune.free_mb_override = 40;
    wait_level(l, 3);
    CHECK_EQ(atomic_load(&l->level), 3);
    fh_log_put(l, FH_REC_RING, b, 20);
    fh_log_put(l, FH_REC_LVL, b, sizeof(fh_rec_lvl));
    fh_log_put(l, FH_REC_MARK, b, sizeof(fh_rec_mark));
    fh_log_tune.free_mb_override = 500;
    wait_level(l, 0);
    CHECK_EQ(atomic_load(&l->level), 0);
    fh_log_put(l, FH_REC_POST, b, 20);
    fh_log_wait_idle(l);
    uint32_t dr[FH_REC_DROP_N];
    fh_log_stats(l, NULL, dr, NULL);
    CHECK_EQ(dr[FH_REC_POST], 1);
    CHECK_EQ(dr[FH_REC_HUD], 1);
    CHECK_EQ(dr[FH_REC_RING], 1);
    CHECK_EQ(dr[0], 1);
    fh_log_raw(l, raw, 100);
    fh_log_close(l);
    rlist r = read_all(sdir);
    int post = 0, est = 0, ring = 0, lvl = 0, mark = 0;
    for (int i = 0; i < r.n; i++) {
        post += r.r[i].type == FH_REC_POST;
        est += r.r[i].type == FH_REC_EST;
        ring += r.r[i].type == FH_REC_RING;
        lvl += r.r[i].type == FH_REC_LVL;
        mark += r.r[i].type == FH_REC_MARK;
    }
    CHECK_EQ(post, 2);
    CHECK_EQ(est, 1);
    CHECK_EQ(ring, 1);
    CHECK_EQ(lvl + mark, 2);
    rlist_free(&r);
    char p[PATH_MAX + 80];
    snprintf(p, sizeof p, "%s/raw-000.bin", sdir);
    CHECK_EQ(file_size(p), 100);
}

static void t_write_error(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "werr");
    fh_log_tune.statvfs_ms = 10;
    fh_log *l = open_log(d, 0);
    char sdir[PATH_MAX];
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l));
    uint8_t b[200];
    memset(b, 0x21, sizeof b);
    fh_rec_lvl lv0;
    memset(&lv0, 0, sizeof lv0);
    memcpy(b, &lv0, sizeof lv0);
    int sz = sizeof lv0;
    for (int i = 0; i < 20; i++) fh_log_put_at(l, FH_REC_LVL, (uint64_t)i, b, sz);
    fh_log_wait_idle(l);

    int saved = dup(l->fd), full = open("/dev/full", O_WRONLY);
    CHECK(saved >= 0 && full >= 0);
    dup2(full, l->fd);
    close(full);
    for (int i = 20; i < 40; i++) fh_log_put_at(l, FH_REC_LVL, (uint64_t)i, b, sz);
    fh_log_wait_idle(l);
    wait_level(l, 3);
    CHECK_EQ(atomic_load(&l->level), 3);
    CHECK(l->werr >= 1);
    CHECK(atomic_load(&l->drops[19]) >= 1);

    dup2(saved, l->fd);
    close(saved);
    for (int i = 40; i < 50; i++) fh_log_put_at(l, FH_REC_LVL, (uint64_t)i, b, sz);
    fh_log_wait_idle(l);
    wait_level(l, 0);
    CHECK_EQ(atomic_load(&l->level), 0);
    fh_log_close(l);
    rlist r = read_all(sdir);
    int early = 0, late = 0, mid = 0;
    for (int i = 0; i < r.n; i++) {
        if (r.r[i].type != FH_REC_LVL) continue;
        if (r.r[i].t < 20) early++;
        else if (r.r[i].t < 40) mid++;
        else late++;
    }
    CHECK_EQ(early, 20);
    CHECK_EQ(mid, 0);
    CHECK_EQ(late, 10);
    rlist_free(&r);
}

static void t_overflow(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "overflow");
    fh_log_tune.queue_bytes = 16384;
    fh_log *l = open_log(d, 1);
    char sdir[PATH_MAX];
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l));
    fh_log_tune.hold = 1;
    msleep(80);
    uint8_t b[200];
    int hud_sent = 0;
    while (atomic_load(&l->drops[FH_REC_HUD]) == 0 && hud_sent < 1000) {
        int len = gen(FH_REC_HUD, (uint32_t)hud_sent, b);
        fh_log_put_at(l, FH_REC_HUD, (uint64_t)hud_sent++, b, len);
    }
    CHECK(hud_sent < 1000);
    CHECK(l->qused > 16384 / 2 - 60 && l->qused <= 16384 / 2);
    CHECK_EQ(atomic_load(&l->drops[FH_REC_LVL]), 0);
    int blk_sent = 0;
    while (atomic_load(&l->drops[FH_REC_BLK]) == 0 && blk_sent < 1000) {
        int len = gen(FH_REC_BLK, 3, b);
        fh_log_put_at(l, FH_REC_BLK, 10000 + (uint64_t)blk_sent++, b, len);
    }
    CHECK(l->qused <= 16384 / 4 * 3);
    CHECK_EQ(atomic_load(&l->drops[FH_REC_LVL]), 0);
    uint8_t rawb[100] = { 7 };
    fh_log_raw(l, rawb, 100);
    CHECK(atomic_load(&l->drops[0]) >= 1);
    int lvl_sent = 0;
    while (atomic_load(&l->drops[FH_REC_LVL]) < 5 && lvl_sent < 1000) {
        int len = gen(FH_REC_LVL, 3, b);
        fh_log_put_at(l, FH_REC_LVL, 20000 + (uint64_t)lvl_sent++, b, len);
    }
    CHECK(l->qused <= 16384);
    CHECK(l->qused > 16384 - 400);
    uint32_t drop_hud = atomic_load(&l->drops[FH_REC_HUD]), drop_blk = atomic_load(&l->drops[FH_REC_BLK]),
             drop_lvl = atomic_load(&l->drops[FH_REC_LVL]);
    uint32_t drops_stat[FH_REC_DROP_N];
    fh_log_stats(l, NULL, drops_stat, NULL);
    CHECK_EQ(drops_stat[FH_REC_HUD], drop_hud);
    CHECK_EQ(drops_stat[FH_REC_LVL], drop_lvl);
    fh_log_tune.hold = 0;
    fh_log_wait_idle(l);
    CHECK_EQ(l->qused, 0);
    fh_log_close(l);
    rlist r = read_all(sdir);
    int hud = 0, blk = 0, lvl = 0;
    for (int i = 0; i < r.n; i++) {
        hud += r.r[i].type == FH_REC_HUD;
        blk += r.r[i].type == FH_REC_BLK;
        lvl += r.r[i].type == FH_REC_LVL;
    }
    CHECK_EQ(hud + (int)drop_hud, hud_sent);
    CHECK_EQ(blk + (int)drop_blk, blk_sent);
    CHECK_EQ(lvl + (int)drop_lvl, lvl_sent);
    CHECK_EQ(r.skipped, 0);
    rlist_free(&r);
}

typedef struct { fh_log *l; int id, n; } prod;
static void *producer(void *a) {
    prod *p = a;
    for (int i = 0; i < p->n; i++) {
        uint8_t b[24];
        memcpy(b, &p->id, 4);
        memcpy(b + 4, &i, 4);
        memset(b + 8, 0x33, 16);
        fh_log_put(p->l, FH_REC_TXT, b, sizeof b);
        if (i % 1000 == 0) fh_log_put(p->l, FH_REC_KEY, b, 3);
    }
    return NULL;
}

static void t_threads(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "threads");
    fh_log_tune.chunk_bytes = 500000;
    fh_log *l = open_log(d, 0);
    char sdir[PATH_MAX];
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l));
    enum { NT = 4, N = 30000 };
    pthread_t th[NT];
    prod pr[NT];
    for (int i = 0; i < NT; i++) {
        pr[i] = (prod){ l, i, N };
        pthread_create(&th[i], NULL, producer, &pr[i]);
    }
    for (int i = 0; i < NT; i++) pthread_join(th[i], NULL);
    fh_log_wait_idle(l);
    uint32_t dr[FH_REC_DROP_N];
    fh_log_stats(l, NULL, dr, NULL);
    fh_log_close(l);
    rlist r = read_all(sdir);
    int texts = 0, next[NT] = { 0 }, order_ok = 1;
    for (int i = 0; i < r.n; i++) {
        if (r.r[i].type != FH_REC_TXT) continue;
        texts++;
        int id, seq;
        memcpy(&id, r.r[i].p, 4);
        memcpy(&seq, r.r[i].p + 4, 4);
        if (id < 0 || id >= NT || seq < next[id]) { order_ok = 0; continue; }
        next[id] = seq + 1;
    }
    CHECK_EQ(texts + (int)dr[FH_REC_TXT], NT * N);
    CHECK(order_ok);
    CHECK_EQ(r.skipped, 0);
    printf("  threads: %d of %d records kept, %u dropped\n", texts, NT * N, dr[FH_REC_TXT]);
    rlist_free(&r);
}

static void make_fake_session(const char *dir, const char *name, int kb, int keep, int stray) {
    char p[PATH_MAX + 120];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    mkdir(p, 0755);
    uint8_t *b = calloc(1, (size_t)kb * 1000);
    snprintf(p, sizeof p, "%s/%s/fh-000.fhl", dir, name);
    spit(p, b, (size_t)kb * 1000);
    snprintf(p, sizeof p, "%s/%s/meta.txt", dir, name);
    spit(p, (const uint8_t *)"x", 1);
    if (keep) {
        snprintf(p, sizeof p, "%s/%s/keep", dir, name);
        spit(p, (const uint8_t *)"", 0);
    }
    if (stray) {
        snprintf(p, sizeof p, "%s/%s/notes.md", dir, name);
        spit(p, (const uint8_t *)"mine", 4);
    }
    free(b);
}

static int exists(const char *dir, const char *name) {
    char p[PATH_MAX + 120];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    return access(p, F_OK) == 0;
}

static void t_prune(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "prune");
    fh_log_tune.mb_bytes = 1000;
    make_fake_session(d, "20200101-000000-0001", 90, 1, 0);
    make_fake_session(d, "20200102-000000-0002", 90, 0, 0);
    make_fake_session(d, "20200103-000000-0003", 90, 0, 1);
    make_fake_session(d, "20200104-000000-0004", 90, 0, 0);
    make_fake_session(d, "20200105-000000-0005", 90, 0, 0);
    char other[PATH_MAX + 40];
    snprintf(other, sizeof other, "%s/photos", d);
    mkdir(other, 0755);
    snprintf(other, sizeof other, "%s/photos/a.jpg", d);
    spit(other, (const uint8_t *)"jpg", 3);
    snprintf(other, sizeof other, "%s/DJI_0001", d);
    mkdir(other, 0755);

    fh_log_opt o = { .dir = d, .cap_total_mb = 400, .cap_session_mb = 100 };
    fh_log *l = fh_log_open(&o, "b", "f");
    CHECK(l != NULL);
    CHECK(exists(d, "20200101-000000-0001"));
    CHECK(!exists(d, "20200102-000000-0002"));
    CHECK(exists(d, "20200103-000000-0003/notes.md"));
    CHECK(!exists(d, "20200103-000000-0003/fh-000.fhl"));
    CHECK(!exists(d, "20200104-000000-0004"));
    CHECK(exists(d, "20200105-000000-0005"));
    CHECK(exists(d, "photos/a.jpg"));
    CHECK(exists(d, "DJI_0001"));
    CHECK_EQ(l->cap_sess, 100 * 1000);
    fh_log_close(l);

    fresh_dir(d, "prune2");
    make_fake_session(d, "20200101-000000-0001", 90, 1, 0);
    o = (fh_log_opt){ .dir = d, .cap_total_mb = 50, .cap_session_mb = 100 };
    CHECK(fh_log_open(&o, "b", "f") == NULL);
    CHECK(exists(d, "20200101-000000-0001"));
    o.cap_total_mb = 150;
    l = fh_log_open(&o, "b", "f");
    CHECK(l != NULL);
    CHECK_EQ(l->cap_sess, 150 * 1000 - 90 * 1000 - 1);
    fh_log_close(l);
}

static void t_meta(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "meta");
    fh_log_tune.meta_ms = 30;
    fh_log_tune.fsync_ms = 30;
    fh_log *l = open_log(d, 1);
    char sdir[PATH_MAX], p[PATH_MAX + 80];
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l));
    sess_path(l, "meta.txt", p);
    size_t n;
    uint8_t *m = slurp(p, &n);
    m[n] = 0;
    CHECK(strstr((char *)m, "running=1") != NULL);
    CHECK(strstr((char *)m, "mark.") == NULL);
    free(m);

    fh_rec_mark mk;
    memset(&mk, 0, sizeof mk);
    mk.number = 7;
    mk.kind = 2;
    fh_log_put(l, FH_REC_MARK, &mk, sizeof mk);
    mk.number = 8;
    fh_log_put(l, FH_REC_MARK, &mk, sizeof mk);
    fh_rec_chan ch = { 5740, 0x6041, 12345 };
    fh_log_put(l, FH_REC_CHAN, &ch, sizeof ch);
    const char *cfg = "arrow=3D\nlog_raw=1\n";
    fh_log_put(l, FH_REC_CFG, cfg, (int)strlen(cfg));
    const char *cal = "v=1\nresid=123\nant.0=1 2 3\nmask.00=0101\ncrc=77\nmade=5\n";
    fh_log_put(l, FH_REC_CAL, cal, (int)strlen(cal));
    fh_rec_stat st;
    memset(&st, 0, sizeof st);
    st.q_lvl = 12;
    st.s2w_skipped = 3;
    st.est_us_d10 = 25;
    fh_log_put(l, FH_REC_STAT, &st, sizeof st);
    int found = 0;
    for (int i = 0; i < 100 && !found; i++) {
        msleep(30);
        m = slurp(p, &n);
        m[n] = 0;
        found = strstr((char *)m, "mark.8=") != NULL && strstr((char *)m, "stat.q_lvl=12") != NULL;
        free(m);
    }
    CHECK(found);
    fh_log_flush(l);
    fh_log_close(l);
    m = slurp(p, &n);
    m[n] = 0;
    const char *s = (char *)m;
    CHECK(strstr(s, "running=0") && strstr(s, "end_utc="));
    CHECK(strstr(s, "mark.7=") && strstr(s, "kind=2"));
    CHECK(strstr(s, "channel_mhz=5740"));
    CHECK(strstr(s, "cfg.arrow=3D\n") && strstr(s, "cfg.log_raw=1\n"));
    CHECK(strstr(s, "cal.resid=123\n") && strstr(s, "cal.made=5\n"));
    CHECK(!strstr(s, "ant.0") && !strstr(s, "mask.00") && !strstr(s, "cal.crc"));
    CHECK(strstr(s, "stat.est_us=2\n") && strstr(s, "stat.s2w_skipped=3\n"));
    CHECK(strstr(s, "count.MARK=2\n") && strstr(s, "chunks=1\n"));
    CHECK(!strchr(s, '\xe2'));
    free(m);
    snprintf(p, sizeof p, "%s/meta.txt.tmp", sdir);
    CHECK(access(p, F_OK) != 0);
}

static void t_fhlog(void) {
    char d[PATH_MAX], sdir[PATH_MAX], outp[PATH_MAX + 20];
    fresh_dir(d, "fhlog");
    make_session(d, 60, sdir);
    FILE *o = tmpfile();
    char *info[] = { "fhlog", "info", sdir };
    CHECK_EQ(fhlog_run(3, info, o, stderr), 0);
    rewind(o);
    char text[4096];
    size_t n = fread(text, 1, sizeof text - 1, o);
    text[n] = 0;
    CHECK(strstr(text, "session: ") && strstr(text, "build: test-build") && strstr(text, "records: 61"));
    CHECK(strstr(text, "LVL") && strstr(text, "marks: "));
    fclose(o);

    char timed[PATH_MAX], path[PATH_MAX + 20];
    fresh_dir(timed, "fhlog-startup");
    snprintf(path, sizeof path, "%s/fh-000.fhl", timed);
    uint8_t buf[4 * (FH_REC_HEAD + 1 + FH_REC_TAIL)];
    size_t len = encode(buf, FH_REC_CAL, 0, "x", 1);
    len += encode(buf + len, FH_REC_TXT, 9000000, "a", 1);
    len += encode(buf + len, FH_REC_TXT, 0, "b", 1);
    len += encode(buf + len, FH_REC_TXT, 10500000, "c", 1);
    spit(path, buf, len);
    o = tmpfile();
    CHECK_EQ(cmd_info(timed, o, stderr), 0);
    rewind(o);
    n = fread(text, 1, sizeof text - 1, o);
    text[n] = 0;
    CHECK(strstr(text, "span: 1.500 s") && strstr(text, "records: 4"));
    fclose(o);

    char *check[] = { "fhlog", "check", sdir };
    o = tmpfile();
    CHECK_EQ(fhlog_run(3, check, o, stderr), 0);
    rewind(o);
    n = fread(text, 1, sizeof text - 1, o);
    text[n] = 0;
    CHECK(strstr(text, "OK: 61 records, 1 chunk"));
    fclose(o);

    static const char *const names[] = { "HDR", "lvl", "3", "IMU", "BLK", "EST", "POST", "RING", "HUD", "KEY", "MARK",
                                         "SYNC", "CFG", "CAL", "SRC", "SVC", "STAT", "TXT", "PH" };
    for (int t = 0; t < FH_REC_TYPES - 1; t++) {
        char *csv[] = { "fhlog", "csv", (char *)names[t], sdir };
        o = tmpfile();
        CHECK_EQ(fhlog_run(4, csv, o, stderr), 0);
        rewind(o);
        int lines = 0, c;
        while ((c = fgetc(o)) != EOF) lines += c == '\n';
        if (t == 0) CHECK_EQ(lines, 2);
        if (t == 1) CHECK(lines > 1);
        fclose(o);
    }
    {
        char *csv[] = { "fhlog", "csv", "MARK", sdir };
        o = tmpfile();
        fhlog_run(4, csv, o, stderr);
        rewind(o);
        n = fread(text, 1, sizeof text - 1, o);
        text[n] = 0;
        CHECK(strncmp(text, "t_us,number,kind,q0,q1,q2,q3,block_cdb0", 39) == 0);
        fclose(o);
    }
    char *bad[] = { "fhlog", "csv", "NOPE", sdir };
    FILE *e = tmpfile();
    CHECK_EQ(fhlog_run(4, bad, tmpfile(), e), 2);
    fclose(e);
    char *missing[] = { "fhlog", "check", "/nonexistent/fh" };
    CHECK_EQ(fhlog_run(3, missing, tmpfile(), tmpfile()), 2);
    char *usage[] = { "fhlog" };
    CHECK_EQ(fhlog_run(1, usage, tmpfile(), tmpfile()), 2);

    snprintf(outp, sizeof outp, "%s/fh-000.fhl", sdir);
    size_t sz;
    uint8_t *bytes = slurp(outp, &sz);
    bytes[sz / 2] ^= 0x55;
    spit(outp, bytes, sz);
    o = tmpfile();
    CHECK_EQ(fhlog_run(3, check, o, stderr), 1);
    rewind(o);
    n = fread(text, 1, sizeof text - 1, o);
    text[n] = 0;
    CHECK(strstr(text, "FAIL") && strstr(text, "skipped as damage"));
    fclose(o);
    spit(outp, bytes, sz / 2);
    o = tmpfile();
    CHECK_EQ(fhlog_run(3, check, o, stderr), 1);
    fclose(o);
    free(bytes);

    char empty[PATH_MAX];
    fresh_dir(empty, "fhlog-empty");
    char *ec[] = { "fhlog", "check", empty };
    o = tmpfile();
    CHECK_EQ(fhlog_run(3, ec, o, stderr), 1);
    fclose(o);

    char odd[PATH_MAX], oddp[PATH_MAX + 20];
    fresh_dir(odd, "fhlog-odd");
    snprintf(oddp, sizeof oddp, "%s/fh-000.fhl", odd);
    uint8_t wrong[FH_REC_HEAD + 5 + FH_REC_TAIL];
    uint8_t pl[5] = { 1, 2, 3, 4, 5 };
    size_t wn = encode(wrong, FH_REC_EST, 5, pl, 5);
    spit(oddp, wrong, wn);
    char *oc[] = { "fhlog", "check", odd };
    o = tmpfile();
    CHECK_EQ(fhlog_run(3, oc, o, stderr), 1);
    rewind(o);
    n = fread(text, 1, sizeof text - 1, o);
    text[n] = 0;
    CHECK(strstr(text, "not a header") && strstr(text, "wrong length"));
    fclose(o);
}

static void t_cli_binary(void) {
    const char *bin = getenv("FHLOG");
    if (!bin) {
        printf("  FHLOG not set: the standalone binary is not exercised\n");
        return;
    }
    char d[PATH_MAX], sdir[PATH_MAX];
    fresh_dir(d, "cli");
    make_session(d, 20, sdir);
    char cmd[PATH_MAX * 2 + 40];
    snprintf(cmd, sizeof cmd, "%s check %s >/dev/null", bin, sdir);
    CHECK_EQ(system(cmd), 0);
    snprintf(cmd, sizeof cmd, "%s >/dev/null 2>&1", bin);
    int st = system(cmd);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 2);
}

/* One hour at the plan's rates (kB/s: LVL 6, IMU 4, BLK 3.6, POST 1, EST 0.8, HUD 0.6, RING 0.5, rest 0.3). */
static void t_rate(void) {
    char d[PATH_MAX];
    tune_reset();
    fresh_dir(d, "rate");
    fh_log *l = open_log(d, 0);
    char sdir[PATH_MAX];
    snprintf(sdir, sizeof sdir, "%s", fh_log_session_dir(l));
    uint8_t b[8192];
    uint64_t sim_us = 0;
    uint64_t counts[FH_REC_TYPES] = { 0 };
    for (int sec = 0; sec < 3600; sec++) {
        for (int k = 0; k < 10; k++) {
            uint64_t t = (uint64_t)sec * 1000000 + (uint64_t)k * 100000;
            sim_us = t;
            int len;
            gen(FH_REC_LVL, 29, b);
            uint16_t n100 = 100;
            memcpy(b + offsetof(fh_rec_lvl, n), &n100, sizeof n100);
            len = sizeof(fh_rec_lvl) + 100 * sizeof(fh_rec_lvl_s);
            fh_log_put_at(l, FH_REC_LVL, t, b, len);
            len = gen(FH_REC_IMU, 9, b);
            fh_log_put_at(l, FH_REC_IMU, t, b, len);
            len = gen(FH_REC_BLK, 9, b);
            fh_log_put_at(l, FH_REC_BLK, t, b, len);
            len = gen(FH_REC_EST, (uint32_t)k, b);
            fh_log_put_at(l, FH_REC_EST, t, b, len);
            counts[FH_REC_LVL]++; counts[FH_REC_IMU]++; counts[FH_REC_BLK]++; counts[FH_REC_EST]++;
            if (k % 5 == 0) { len = gen(FH_REC_RING, 1, b); fh_log_put_at(l, FH_REC_RING, t, b, len); counts[FH_REC_RING]++; }
        }
        for (int k = 0; k < 20; k++) {
            int len = gen(FH_REC_HUD, (uint32_t)k, b);
            fh_log_put_at(l, FH_REC_HUD, sim_us + (uint64_t)k * 50000, b, len);
            counts[FH_REC_HUD]++;
        }
        static const int per_sec[] = { FH_REC_POST, FH_REC_SYNC, FH_REC_SVC, FH_REC_STAT, FH_REC_CHAN };
        for (size_t i = 0; i < sizeof per_sec / sizeof *per_sec; i++) {
            int len = gen(per_sec[i], (uint32_t)sec, b);
            fh_log_put_at(l, per_sec[i], sim_us, b, len);
            counts[per_sec[i]]++;
        }
        if (sec % 60 == 59) fh_log_wait_idle(l);
    }
    uint32_t dr[FH_REC_DROP_N];
    uint64_t by;
    int lv;
    fh_log_wait_idle(l);
    fh_log_stats(l, &by, dr, &lv);
    fh_log_close(l);
    uint32_t dropped = 0;
    for (int i = 0; i < FH_REC_DROP_N; i++) dropped += dr[i];
    CHECK_EQ(dropped, 0);
    CHECK_EQ(lv, 0);

    long sum = 0;
    int nchunks = 0;
    for (int i = 0; i < 64; i++) {
        char p[PATH_MAX + 80];
        snprintf(p, sizeof p, "%s/fh-%03d.fhl", sdir, i);
        long s = file_size(p);
        if (s < 0) break;
        sum += s;
        nchunks++;
        CHECK(s <= 32L << 20);
    }
    double mb = (double)sum / (1 << 20);
    printf("  one hour: %.1f MB in %d chunks (%.1f kB/s)\n", mb, nchunks, (double)sum / 3600 / 1000);
    CHECK(mb > 50 && mb < 70);
    CHECK_EQ(by, sum);
    CHECK_EQ(nchunks, (sum + (32L << 20) - 1) / (32L << 20));

    fh_logread *rd = fh_logread_open(sdir);
    uint64_t seen[FH_REC_TYPES] = { 0 };
    fh_rec rec;
    while (fh_logread_next(rd, &rec)) seen[rec.type]++;
    CHECK_EQ(fh_logread_skipped(rd), 0);
    fh_logread_close(rd);
    for (int t = FH_REC_LVL; t < FH_REC_TYPES; t++) CHECK_EQ(seen[t], counts[t]);
}

int main(int argc, char **argv) {
    const char *tmp = getenv("TMPDIR");
    snprintf(root, sizeof root, "%s/fh-log-test-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(root)) { perror("mkdtemp"); return 2; }
    static const struct { const char *name; void (*fn)(void); } tests[] = {
        { "open_fail", t_open_fail }, { "roundtrip", t_roundtrip }, { "invalid_calls", t_invalid_calls },
        { "truncate", t_truncate }, { "damage", t_damage }, { "chunks", t_chunks }, { "degrade", t_degrade },
        { "free_space", t_free_space }, { "write_error", t_write_error }, { "overflow", t_overflow },
        { "threads", t_threads }, { "prune", t_prune }, { "meta", t_meta }, { "fhlog", t_fhlog },
        { "cli_binary", t_cli_binary }, { "rate", t_rate },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof tests / sizeof *tests; i++) {
        if (argc > 1) {
            int want = 0;
            for (int a = 1; a < argc; a++) want |= !strcmp(argv[a], tests[i].name);
            if (!want) continue;
        }
        int before = failures;
        tests[i].fn();
        printf("%s %s\n", failures == before ? "PASS" : "FAIL", tests[i].name);
        bad |= failures != before;
        fflush(stdout);
    }
    rmtree(root);
    printf(bad ? "FAIL: %d check(s) failed\n" : "PASS: all\n", failures);
    return bad ? 1 : 0;
}
