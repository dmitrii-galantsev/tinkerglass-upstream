/*
 * E0c: scoped off-head type-0 gate for libew_gls.
 *
 * Type 0 (cameras only) has no native proximity check in libapp_util, but EW's
 * DuVSTEnableCondition keeps IsVSTSwitchPermitted at 0 while its proximity object reports
 * away, and DuVSTStateSwitchWorker_ToggleNormalVSTState tests a byte that updateVSTEnable
 * recomputes from EW's proximity state. While armed, the exported getter answers 1,
 * updateVSTEnable is re-run with a forced change, and EW's proximity is temporarily
 * pushed attached so EW itself computes the switch worker's cached permission as 1.
 * Restoring disarms the getter, pushes EW proximity away again and re-runs the update so
 * EW's observers and the power/idle and exhibit consumers return to the sensor state.
 *
 * Header-only so host tests can drive it against stand-in symbols.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef RV_GATE_H
#define RV_GATE_H

#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define GATE_SLOTS 16
typedef struct { void **slot; void *old; void *page; size_t pgsz; int prot; uintptr_t seg; } gate_slot;

typedef struct {
    int (*real_update)(void *);
    int (*real_get)(void *);
    void (*real_set)(void *, int);
    void (*real_init)(void *);
    void (*ew_push)(int);
    int armed;
    void *self, *repl_slot;
    int served, nslots, seen_repl;
    uintptr_t seg0;
    gate_slot slots[GATE_SLOTS];
} ew_gate;

static int ew_gate_why(char *why, size_t len, const char *text) {
    if (why && len) snprintf(why, len, "%s", text);
    return -1;
}

static int gate_page_prot(void *addr, int fallback) {
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f) return fallback;
    char line[256];
    int prot = fallback;
    const uintptr_t at = (uintptr_t)addr;
    while (fgets(line, sizeof line, f)) {
        unsigned long lo = 0, hi = 0;
        char perms[8] = {0};
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perms) != 3) continue;
        if (at < lo || at >= hi) continue;
        prot = 0;
        if (perms[0] == 'r') prot |= PROT_READ;
        if (perms[1] == 'w') prot |= PROT_WRITE;
        if (perms[2] == 'x') prot |= PROT_EXEC;
        break;
    }
    fclose(f);
    return prot;
}

static void gate_see(ew_gate *g, void *self) {
    if (self) __atomic_store_n(&g->self, self, __ATOMIC_RELEASE);
}

static int gate_get(ew_gate *g, void *self) {
    gate_see(g, self);
    if (__atomic_load_n(&g->armed, __ATOMIC_ACQUIRE)) {
        __atomic_add_fetch(&g->served, 1, __ATOMIC_RELAXED);
        return 1;
    }
    return g->real_get ? g->real_get(self) : 0;
}

static int gate_update(ew_gate *g, void *self) {
    if (!g->real_update) return 0;
    return g->real_update(self);
}

static int gate_begin(ew_gate *g, char *why, size_t len) {
    if (why && len) why[0] = 0;
    if (!g->real_update || !g->real_get || !g->real_set)
        return ew_gate_why(why, len, "symbols: EW VST condition symbols missing");
    void *self = __atomic_load_n(&g->self, __ATOMIC_ACQUIRE);
    if (!self) return ew_gate_why(why, len, "condition: EW VST condition not seen yet");
    __atomic_store_n(&g->served, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g->armed, 1, __ATOMIC_RELEASE);
    for (int v = 0; v <= 1; v++) {
        g->real_set(self, v);
        g->real_update(self);
    }
    return 0;
}

static int gate_wait_get(ew_gate *g, int want, int tries, int step_ms) {
    if (!g->real_get || !g->self || tries < 1) return 0;
    for (int i = 0; i < tries; i++) {
        if (g->real_get(g->self) == want) return 1;
        if (i + 1 < tries) usleep((useconds_t)(step_ms > 0 ? step_ms : 1) * 1000u);
    }
    return 0;
}

/* EW only recomputes the switch worker's cached permission from its own proximity object;
 * pushing attached through app_util's exported wrapper makes EW itself write permitted=1.
 * The push is asynchronous, so wait for the real getter to read 1 and restore on failure. */
static int gate_arm_proximity(ew_gate *g, int tries, int step_ms, char *why, size_t len) {
    if (why && len) why[0] = 0;
    if (!g->ew_push) return ew_gate_why(why, len, "symbols: EW proximity push symbol missing");
    g->ew_push(0);
    if (gate_wait_get(g, 1, tries, step_ms)) return 0;
    g->ew_push(1);
    return ew_gate_why(why, len, "proximity: EW permission stayed 0 after attached push");
}

/* E0c restores when disarmed, when the view it enabled has been closed again (state 0 after
 * it was on, or 0 from an armed while-open close), or on timeout. It stays armed through the
 * view's ON state so Fox Hunt's close toggle passes on the unworn bench. */
__attribute__((unused)) static int gate_restore_due(int cfg, int state, int from, int opened, uint64_t now, uint64_t until) {
    if (!cfg || now >= until) return 1;
    return state == 0 && (from != 0 || opened);
}

/* E0c arms once per 0 -> 1 change of its switch; a zero seen on any poll re-arms the latch, even
 * on the worker's all-off early exit. */
typedef struct { int seen; } e0c_latch;

__attribute__((unused)) static int e0c_latch_arm(e0c_latch *l, int cfg, int armed) {
    if (!cfg) {
        l->seen = 0;
        return 0;
    }
    if (l->seen || armed) return 0;
    l->seen = 1;
    return 1;
}

static const char *gate_base_name(const char *path) {
    const char *b = strrchr(path, '/');
    return b ? b + 1 : path;
}

static void gate_unpatch_slots(ew_gate *g) {
    for (int i = 0; i < g->nslots; i++) {
        gate_slot *s = &g->slots[i];
        mprotect(s->page, s->pgsz, s->prot | PROT_WRITE);
        __atomic_store_n(s->slot, s->old, __ATOMIC_SEQ_CST);
        mprotect(s->page, s->pgsz, s->prot);
    }
    g->nslots = 0;
}

/* EW's own getter reference is a symbolic reloc in a packed (.rela.dyn APS2) table landing in
 * the RELRO mapping, and bionic's dladdr base does not have to match dl_iterate_phdr's. Scan the
 * library's readable non-executable mappings from /proc/self/maps instead, require the exact
 * firmware count of words holding the resolved getter (or already the preload), and patch/restore. */
static int gate_arm_slots(ew_gate *g, void *repl, int expect, char *why, size_t len) {
    if (why && len) why[0] = 0;
    g->nslots = 0;
    g->seen_repl = 0;
    g->seg0 = 0;
    Dl_info di;
    if (!g->real_get || !dladdr((void *)g->real_get, &di) || !di.dli_fname)
        return ew_gate_why(why, len, "binding: EW getter address not in a loaded library");
    const char *want = gate_base_name(di.dli_fname);
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f) return ew_gate_why(why, len, "binding: maps unavailable");
    const long pg = sysconf(_SC_PAGESIZE);
    if (pg <= 0) { fclose(f); return ew_gate_why(why, len, "page size unavailable"); }
    char line[512];
    int found = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long lo = 0, hi = 0, off = 0;
        char perms[8] = {0}, dev[16] = {0}, path[256] = {0};
        const int n = sscanf(line, "%lx-%lx %7s %lx %15s %*s %255[^\n]", &lo, &hi, perms, &off, dev, path);
        if (n < 4 || !path[0]) continue;
        if (strcmp(gate_base_name(path), want)) continue;
        if (perms[0] != 'r' || perms[2] == 'x') continue;
        uintptr_t a = (lo + 7) & ~(uintptr_t)7;
        for (; a + sizeof(void *) <= hi; a += sizeof(void *)) {
            void *v = __atomic_load_n((void **)a, __ATOMIC_SEQ_CST);
            if (v == (void *)g->real_get) {
                if (g->nslots >= GATE_SLOTS) { bad = 1; break; }
                void *page = (void *)(a & ~((uintptr_t)pg - 1));
                int prot = gate_page_prot(page, PROT_READ);
                if (mprotect(page, (size_t)pg, prot | PROT_WRITE)) { bad = 1; break; }
                __atomic_store_n((void **)a, repl, __ATOMIC_SEQ_CST);
                if (mprotect(page, (size_t)pg, prot) || __atomic_load_n((void **)a, __ATOMIC_SEQ_CST) != repl) {
                    __atomic_store_n((void **)a, v, __ATOMIC_SEQ_CST);
                    bad = 1;
                    break;
                }
                gate_slot *s = &g->slots[g->nslots++];
                s->slot = (void **)a;
                s->old = v;
                s->page = page;
                s->pgsz = (size_t)pg;
                s->prot = prot;
                s->seg = (uintptr_t)lo;
                if (!g->seg0) g->seg0 = (uintptr_t)lo;
                found++;
            } else if (v == repl) {
                if (!g->seen_repl) g->repl_slot = (void *)a;
                g->seen_repl = 1;
                if (!g->seg0) g->seg0 = (uintptr_t)lo;
                found++;
            }
        }
        if (bad) break;
    }
    fclose(f);
    if (bad) {
        gate_unpatch_slots(g);
        return ew_gate_why(why, len, "binding: getter slot patch failed");
    }
    if (found != expect) {
        char msg[96];
        snprintf(msg, sizeof msg, "binding: expected %d EW getter slot(s), found %d", expect, found);
        gate_unpatch_slots(g);
        return ew_gate_why(why, len, msg);
    }
    return 0;
}

static void gate_restore(ew_gate *g) {
    if (!__atomic_load_n(&g->armed, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&g->armed, 0, __ATOMIC_RELEASE);
    void *self = __atomic_load_n(&g->self, __ATOMIC_ACQUIRE);
    if (g->ew_push) g->ew_push(1);
    if (self && g->real_set && g->real_update) {
        g->real_set(self, 1);
        g->real_update(self);
    }
    gate_unpatch_slots(g);
}

#endif
