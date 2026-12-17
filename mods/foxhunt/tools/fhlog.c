// SPDX-License-Identifier: AGPL-3.0-or-later
/* Host tool for a Fox Hunt session directory: fhlog info <dir> | csv <type> <dir> | check <dir>.
 * Build: cc -O2 -o fhlog mods/foxhunt/tools/fhlog.c mods/foxhunt/log/fh_logread.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "../log/fh_logread.h"

static const char *const NAME[FH_REC_TYPES] = {
    "", "HDR", "LVL", "CHAN", "IMU", "BLK", "EST", "POST", "RING", "HUD", "KEY", "MARK", "SYNC", "CFG", "CAL", "SRC",
    "SVC", "STAT", "TXT", "PH"
};

/* 0: the payload is well formed for its type. Text types accept anything. */
static const char *payload_problem(int type, const uint8_t *p, int len) {
#define FIXED(T) if (len != (int)sizeof(T)) return "wrong length"; break
    switch (type) {
    case FH_REC_HDR: FIXED(fh_rec_hdr);
    case FH_REC_CHAN: FIXED(fh_rec_chan);
    case FH_REC_EST: FIXED(fh_rec_est);
    case FH_REC_POST: FIXED(fh_rec_post);
    case FH_REC_RING: FIXED(fh_rec_ring);
    case FH_REC_HUD: FIXED(fh_rec_hud);
    case FH_REC_KEY: FIXED(fh_rec_key);
    case FH_REC_MARK: FIXED(fh_rec_mark);
    case FH_REC_SYNC: FIXED(fh_rec_sync);
    case FH_REC_SRC: FIXED(fh_rec_src);
    case FH_REC_SVC: FIXED(fh_rec_svc);
    case FH_REC_PH: FIXED(fh_rec_ph);
    case FH_REC_STAT: FIXED(fh_rec_stat);
    case FH_REC_LVL: {
        if (len < (int)sizeof(fh_rec_lvl)) return "short";
        fh_rec_lvl h;
        memcpy(&h, p, sizeof h);
        if (h.n > FH_REC_LVL_MAX || len != (int)(sizeof h + h.n * sizeof(fh_rec_lvl_s))) return "bad sample count";
        break;
    }
    case FH_REC_IMU:
    case FH_REC_BLK: {
        size_t one = type == FH_REC_IMU ? sizeof(fh_rec_imu_s) : sizeof(fh_rec_blk_s);
        int max = type == FH_REC_IMU ? FH_REC_IMU_MAX : FH_REC_BLK_MAX;
        if (len < 1 || p[0] < 1 || p[0] > max || len != (int)(1 + p[0] * one)) return "bad sample count";
        break;
    }
    case FH_REC_CFG: case FH_REC_CAL: case FH_REC_TXT: break;
    default: return "unknown type";
    }
    return NULL;
#undef FIXED
}

static void utc(uint64_t ns, char *out, size_t n) {
    time_t s = (time_t)(ns / 1000000000ull);
    struct tm tm;
    gmtime_r(&s, &tm);
    strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static void csv_text(FILE *o, const char *s, int n) {
    fputc('"', o);
    for (int i = 0; i < n && s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') fputs("\"\"", o);
        else if (c == '\n') fputs("\\n", o);
        else if (c == '\r') fputs("\\r", o);
        else if (c < 0x20) fputc(' ', o);
        else fputc(c, o);
    }
    fputc('"', o);
}

static void head_row(FILE *o, const char *cols) { fprintf(o, "t_us,%s\n", cols); }

static void csv_header(FILE *o, int type) {
    switch (type) {
    case FH_REC_HDR: head_row(o, "fmt,chunk,session,realtime_ns,mono_ns,boot_ns,build,mod,fw"); break;
    case FH_REC_PH: head_row(o, "sample_us,mhz,bw,gain,flags,min_coh,p0,p1,p2,p3,packet"); break;
    case FH_REC_LVL: head_row(o, "t_read0_us,t_read1_us,file_id,file_off,tick,dbm0,dbm1,dbm2,dbm3"); break;
    case FH_REC_CHAN: head_row(o, "mhz,msg,tick_unwrapped"); break;
    case FH_REC_IMU: head_row(o, "seq,hub_t_us,mcu_us,q0,q1,q2,q3,recv_us"); break;
    case FH_REC_BLK:
        fputs("t_us,tick_c,imu_seq", o);
        for (int a = 0; a < 4; a++) fprintf(o, ",mean_cdb%d,min%d,max%d,sd_ddb%d", a, a, a, a);
        fputs(",valid,eta_255,r_100,s_ddb\n", o);
        break;
    case FH_REC_EST:
        head_row(o, "ux,uy,uz,sigma_deg,conf,level,range_m,range_f,trend,state,ambiguous,best,ev0,ev1,ev2,p,chi2,qs,"
                    "innov0,innov1,innov2,innov3");
        break;
    case FH_REC_POST:
        fputs("t_us,member,mu_min,mu_max", o);
        for (int i = 0; i < FH_REC_POST_N; i++) fprintf(o, ",post%d", i);
        fputc('\n', o);
        break;
    case FH_REC_RING:
        fputs("t_us,az_deg,quality", o);
        for (int i = 0; i < FH_REC_RING_N; i++) fprintf(o, ",cdb%d", i);
        for (int i = 0; i < FH_REC_RING_N; i++) fprintf(o, ",looks%d", i);
        fputc('\n', o);
        break;
    case FH_REC_HUD: head_row(o, "frame,draw_us_d10,conv_us_d10,present_us_d10,px,boxes,dropped"); break;
    case FH_REC_KEY: head_row(o, "key,state_before,state_after"); break;
    case FH_REC_MARK: head_row(o, "number,kind,q0,q1,q2,q3,block_cdb0,block_cdb1,block_cdb2,block_cdb3"); break;
    case FH_REC_SYNC:
        head_row(o, "realtime_ns,mono_ns,boot_ns,tick_unwrapped,tick_read_us,tick_raw,imu_seq,mcu_us,imu_t_us,file_id,"
                    "file_size,behind");
        break;
    case FH_REC_SRC: head_row(o, "event,err,file_id,name"); break;
    case FH_REC_SVC: head_row(o, "hub_state,analog_state,free_mb"); break;
    case FH_REC_STAT: {
        fputs("t_us,q_lvl,q_imu", o);
        for (int i = 0; i < FH_REC_DROP_N; i++) fprintf(o, ",drop%d", i);
        for (int i = 0; i < 5; i++) fprintf(o, ",cpu_ms%d", i);
        fputs(",est_us_d10,s2w_skipped\n", o);
        break;
    }
    default: head_row(o, "text"); break;
    }
}

#define U(x) (unsigned long long)(x)

static void csv_row(FILE *o, const fh_rec *r) {
    const uint8_t *p = r->payload;
    unsigned long long t = U(r->t_us);
    switch (r->type) {
    case FH_REC_HDR: {
        fh_rec_hdr h;
        memcpy(&h, p, sizeof h);
        fprintf(o, "%llu,%u,%u,", t, h.fmt, h.chunk);
        csv_text(o, h.session, (int)sizeof h.session);
        fprintf(o, ",%llu,%llu,%llu,", U(h.realtime_ns), U(h.mono_ns), U(h.boot_ns));
        csv_text(o, h.build, (int)sizeof h.build);
        fputc(',', o);
        csv_text(o, h.mod, (int)sizeof h.mod);
        fputc(',', o);
        csv_text(o, h.fw, (int)sizeof h.fw);
        fputc('\n', o);
        break;
    }
    case FH_REC_PH: {
        fh_rec_ph s;
        memcpy(&s, p, sizeof s);
        fprintf(o, "%llu,%llu,%u,%u,%d,%u,%u,%u,%u,%u,%u,", t, U(s.sample_us), s.mhz, s.bw, s.gain, s.flags,
                s.min_coh, s.p[0], s.p[1], s.p[2], s.p[3]);
        for (size_t i = 0; i < sizeof s.packet; i++) fprintf(o, "%02x", s.packet[i]);
        fputc('\n', o);
        break;
    }
    case FH_REC_LVL: {
        fh_rec_lvl h;
        memcpy(&h, p, sizeof h);
        for (int i = 0; i < h.n; i++) {
            fh_rec_lvl_s s;
            memcpy(&s, p + sizeof h + i * sizeof s, sizeof s);
            fprintf(o, "%llu,%llu,%llu,%u,%llu,%u,%d,%d,%d,%d\n", t, U(h.t_read0_us), U(h.t_read1_us), h.file_id,
                    U(h.file_off), s.tick, s.dbm[0], s.dbm[1], s.dbm[2], s.dbm[3]);
        }
        break;
    }
    case FH_REC_CHAN: {
        fh_rec_chan c;
        memcpy(&c, p, sizeof c);
        fprintf(o, "%llu,%u,%u,%llu\n", t, c.mhz, c.msg, U(c.tick_unwrapped));
        break;
    }
    case FH_REC_IMU:
        for (int i = 0; i < p[0]; i++) {
            fh_rec_imu_s s;
            memcpy(&s, p + 1 + i * sizeof s, sizeof s);
            fprintf(o, "%llu,%u,%llu,%u,%.9g,%.9g,%.9g,%.9g,%llu\n", t, s.seq, U(s.hub_t_us), s.mcu_us, s.q[0], s.q[1],
                    s.q[2], s.q[3], U(s.recv_us));
        }
        break;
    case FH_REC_BLK:
        for (int i = 0; i < p[0]; i++) {
            fh_rec_blk_s s;
            memcpy(&s, p + 1 + i * sizeof s, sizeof s);
            fprintf(o, "%llu,%llu,%u", t, U(s.tick_c), s.imu_seq);
            for (int a = 0; a < 4; a++) fprintf(o, ",%d,%d,%d,%u", s.ant[a].mean_cdb, s.ant[a].min, s.ant[a].max, s.ant[a].sd_ddb);
            fprintf(o, ",%u,%u,%d,%u\n", s.valid, s.eta_255, s.r_100, s.s_ddb);
        }
        break;
    case FH_REC_EST: {
        fh_rec_est e;
        memcpy(&e, p, sizeof e);
        fprintf(o, "%llu,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%u,%u,%u,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g\n",
                t, e.u[0], e.u[1], e.u[2], e.sigma_deg, e.conf, e.level, e.range_m, e.range_f, e.trend, e.state,
                e.ambiguous, e.best, e.ev[0], e.ev[1], e.ev[2], e.p, e.chi2, e.qs, e.innov[0], e.innov[1], e.innov[2],
                e.innov[3]);
        break;
    }
    case FH_REC_POST: {
        fh_rec_post q;
        memcpy(&q, p, sizeof q);
        fprintf(o, "%llu,%u,%.9g,%.9g", t, q.member, q.mu_min, q.mu_max);
        for (int i = 0; i < FH_REC_POST_N; i++) fprintf(o, ",%u", q.post[i]);
        fputc('\n', o);
        break;
    }
    case FH_REC_RING: {
        fh_rec_ring g;
        memcpy(&g, p, sizeof g);
        fprintf(o, "%llu,%.9g,%.9g", t, g.az_deg, g.quality);
        for (int i = 0; i < FH_REC_RING_N; i++) fprintf(o, ",%d", g.cdb[i]);
        for (int i = 0; i < FH_REC_RING_N; i++) fprintf(o, ",%u", g.looks[i]);
        fputc('\n', o);
        break;
    }
    case FH_REC_HUD: {
        fh_rec_hud h;
        memcpy(&h, p, sizeof h);
        fprintf(o, "%llu,%u,%u,%u,%u,%u,%u,%u\n", t, h.frame, h.draw_us_d10, h.conv_us_d10, h.present_us_d10, h.px,
                h.boxes, h.dropped);
        break;
    }
    case FH_REC_KEY: {
        fh_rec_key k;
        memcpy(&k, p, sizeof k);
        fprintf(o, "%llu,%u,%u,%u\n", t, k.key, k.state_before, k.state_after);
        break;
    }
    case FH_REC_MARK: {
        fh_rec_mark m;
        memcpy(&m, p, sizeof m);
        fprintf(o, "%llu,%u,%u,%.9g,%.9g,%.9g,%.9g,%d,%d,%d,%d\n", t, m.number, m.kind, m.q[0], m.q[1], m.q[2], m.q[3],
                m.block_cdb[0], m.block_cdb[1], m.block_cdb[2], m.block_cdb[3]);
        break;
    }
    case FH_REC_SYNC: {
        fh_rec_sync s;
        memcpy(&s, p, sizeof s);
        fprintf(o, "%llu,%llu,%llu,%llu,%llu,%llu,%u,%u,%u,%llu,%u,%llu,%llu\n", t, U(s.realtime_ns), U(s.mono_ns),
                U(s.boot_ns), U(s.tick_unwrapped), U(s.tick_read_us), s.tick_raw, s.imu_seq, s.mcu_us, U(s.imu_t_us),
                s.file_id, U(s.file_size), U(s.behind));
        break;
    }
    case FH_REC_SRC: {
        fh_rec_src s;
        memcpy(&s, p, sizeof s);
        fprintf(o, "%llu,%u,%d,%u,", t, s.event, s.err, s.file_id);
        csv_text(o, s.name, (int)sizeof s.name);
        fputc('\n', o);
        break;
    }
    case FH_REC_SVC: {
        fh_rec_svc s;
        memcpy(&s, p, sizeof s);
        fprintf(o, "%llu,%u,%u,%u\n", t, s.hub_state, s.analog_state, s.free_mb);
        break;
    }
    case FH_REC_STAT: {
        fh_rec_stat s;
        memcpy(&s, p, sizeof s);
        fprintf(o, "%llu,%u,%u", t, s.q_lvl, s.q_imu);
        for (int i = 0; i < FH_REC_DROP_N; i++) fprintf(o, ",%u", s.drop[i]);
        for (int i = 0; i < 5; i++) fprintf(o, ",%u", s.cpu_ms[i]);
        fprintf(o, ",%u,%u\n", s.est_us_d10, s.s2w_skipped);
        break;
    }
    default:
        fprintf(o, "%llu,", t);
        csv_text(o, (const char *)p, r->len);
        fputc('\n', o);
        break;
    }
}

static int parse_type(const char *s) {
    char *end;
    long v = strtol(s, &end, 10);
    if (*s && !*end) return v >= 1 && v < FH_REC_TYPES ? (int)v : -1;
    for (int t = 1; t < FH_REC_TYPES; t++)
        if (!strcasecmp(s, NAME[t])) return t;
    return -1;
}

static int cmd_csv(const char *type_s, const char *dir, FILE *out, FILE *err) {
    int type = parse_type(type_s);
    if (type < 0) {
        fprintf(err, "fhlog: unknown record type '%s'\n", type_s);
        return 2;
    }
    fh_logread *r = fh_logread_open(dir);
    if (!r) {
        fprintf(err, "fhlog: cannot open %s\n", dir);
        return 2;
    }
    csv_header(out, type);
    fh_rec rec;
    while (fh_logread_next(r, &rec))
        if (rec.type == type && !payload_problem(type, rec.payload, rec.len)) csv_row(out, &rec);
    uint64_t sk = fh_logread_skipped(r);
    fh_logread_close(r);
    if (sk) fprintf(err, "fhlog: skipped %llu damaged bytes\n", U(sk));
    return 0;
}

static int cmd_info(const char *dir, FILE *out, FILE *err) {
    fh_logread *r = fh_logread_open(dir);
    if (!r) {
        fprintf(err, "fhlog: cannot open %s\n", dir);
        return 2;
    }
    uint64_t count[FH_REC_TYPES] = { 0 }, bytes[FH_REC_TYPES] = { 0 }, t0 = 0, t1 = 0, total = 0;
    int chunks = 0, have_hdr = 0, nmarks = 0, have_time = 0;
    fh_rec_hdr first;
    fh_rec_stat last_stat = {0};
    int have_stat = 0;
    fh_rec rec;
    char marks[2048] = "";
    while (fh_logread_next(r, &rec)) {
        if (rec.type < 1 || rec.type >= FH_REC_TYPES) continue;
        if (rec.t_us != 0) {
            if (!have_time || rec.t_us < t0) t0 = rec.t_us;
            if (rec.t_us > t1) t1 = rec.t_us;
            have_time = 1;
        }
        total++;
        count[rec.type]++;
        bytes[rec.type] += (uint64_t)rec.len + FH_REC_HEAD + FH_REC_TAIL;
        if (payload_problem(rec.type, rec.payload, rec.len)) continue;
        if (rec.type == FH_REC_HDR) {
            if (!have_hdr) memcpy(&first, rec.payload, sizeof first);
            have_hdr = 1;
            chunks++;
        } else if (rec.type == FH_REC_STAT) {
            memcpy(&last_stat, rec.payload, sizeof last_stat);
            have_stat = 1;
        } else if (rec.type == FH_REC_MARK) {
            fh_rec_mark m;
            memcpy(&m, rec.payload, sizeof m);
            size_t n = strlen(marks);
            if (n < sizeof marks - 24) snprintf(marks + n, sizeof marks - n, "%s%u", nmarks ? " " : "", m.number);
            nmarks++;
        }
    }
    uint64_t sk = fh_logread_skipped(r);
    fh_logread_close(r);
    fprintf(out, "dir: %s\n", dir);
    if (have_hdr) {
        char ts[40];
        utc(first.realtime_ns, ts, sizeof ts);
        fprintf(out, "session: %.24s\nstart: %s\nbuild: %.32s\nmod: %.16s\nfirmware: %.16s\n", first.session, ts,
                first.build, first.mod, first.fw);
    } else {
        fprintf(out, "session: (no header)\n");
    }
    fprintf(out, "chunks: %d\nrecords: %llu\nskipped bytes: %llu\nspan: %.3f s\n", chunks, U(total), U(sk),
            total ? (double)(t1 - t0) / 1e6 : 0.0);
    fprintf(out, "%-6s %10s %12s\n", "type", "records", "bytes");
    for (int t = 1; t < FH_REC_TYPES; t++)
        if (count[t]) fprintf(out, "%-6s %10llu %12llu\n", NAME[t], U(count[t]), U(bytes[t]));
    if (nmarks) fprintf(out, "marks: %d (%s)\n", nmarks, marks);
    if (have_stat) {
        fprintf(out, "last STAT: q_lvl %u q_imu %u est_us %.1f s2w_skipped %u\n", last_stat.q_lvl, last_stat.q_imu,
                last_stat.est_us_d10 / 10.0, last_stat.s2w_skipped);
        for (int i = 0; i < FH_REC_DROP_N; i++)
            if (last_stat.drop[i])
                fprintf(out, "  dropped %s: %u\n", i == 0 ? "raw" : i < FH_REC_PH ? NAME[i] : "bad calls", last_stat.drop[i]);
    }
    return 0;
}

static int cmd_check(const char *dir, FILE *out, FILE *err) {
    fh_logread *r = fh_logread_open(dir);
    if (!r) {
        fprintf(err, "fhlog: cannot open %s\n", dir);
        return 2;
    }
    int problems = 0, shown = 0, expect_chunk = 0;
    uint64_t total = 0, idx = 0;
    fh_rec rec;
#define PROBLEM(...) do { problems++; if (shown++ < 20) { fprintf(out, "problem: " __VA_ARGS__); fputc('\n', out); } } while (0)
    while (fh_logread_next(r, &rec)) {
        if (rec.type < 1 || rec.type >= FH_REC_TYPES) {
            PROBLEM("record %llu: unknown type %d", U(idx), rec.type);
        } else {
            const char *why = payload_problem(rec.type, rec.payload, rec.len);
            if (why) {
                PROBLEM("record %llu (%s): %s", U(idx), NAME[rec.type], why);
            } else if (rec.type == FH_REC_HDR) {
                fh_rec_hdr h;
                memcpy(&h, rec.payload, sizeof h);
                if (h.fmt != FH_REC_FMT) PROBLEM("record %llu: format %u, expected %d", U(idx), h.fmt, FH_REC_FMT);
                if (h.chunk != expect_chunk) PROBLEM("record %llu: chunk %u, expected %d", U(idx), h.chunk, expect_chunk);
                expect_chunk = h.chunk + 1;
            }
        }
        if (!idx && rec.type != FH_REC_HDR) PROBLEM("the first record is not a header");
        total++;
        idx++;
    }
    uint64_t sk = fh_logread_skipped(r);
    fh_logread_close(r);
    if (!total) PROBLEM("no records");
    if (sk) PROBLEM("%llu bytes skipped as damage", U(sk));
    if (problems > shown) fprintf(out, "... and %d more\n", problems - shown);
    if (problems) {
        fprintf(out, "FAIL: %d problem%s in %llu records\n", problems, problems == 1 ? "" : "s", U(total));
        return 1;
    }
    fprintf(out, "OK: %llu records, %d chunk%s, no damage\n", U(total), expect_chunk, expect_chunk == 1 ? "" : "s");
    return 0;
#undef PROBLEM
}

int fhlog_run(int argc, char **argv, FILE *out, FILE *err) {
    if (argc == 3 && !strcmp(argv[1], "info")) return cmd_info(argv[2], out, err);
    if (argc == 4 && !strcmp(argv[1], "csv")) return cmd_csv(argv[2], argv[3], out, err);
    if (argc == 3 && !strcmp(argv[1], "check")) return cmd_check(argv[2], out, err);
    fprintf(err, "usage: %s info <session dir> | csv <type> <session dir> | check <session dir>\n", argv[0]);
    fprintf(err, "types:");
    for (int t = 1; t < FH_REC_TYPES; t++) fprintf(err, " %s", NAME[t]);
    fputc('\n', err);
    return 2;
}

#ifndef FHLOG_NO_MAIN
int main(int argc, char **argv) { return fhlog_run(argc, argv, stdout, stderr); }
#endif
