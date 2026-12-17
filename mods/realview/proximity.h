/*
 * Scoped proximity bypass for the virtual Real View start.
 *
 * libapp_util.so calls ProximityManager::getAway() through its PLT from both
 * VirtualLvManager::doSetVirtualLvState and the periodic glasses heartbeat. The hook
 * replaces only the GOT slot's pointer while Real View's one-shot start is armed, and
 * answers false only when the return address falls inside doSetVirtualLvState. Every
 * other caller, the heartbeat included, still gets the real sensor state.
 *
 * Header-only so a host test can drive it against stand-in libraries.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef RV_PROXIMITY_H
#define RV_PROXIMITY_H

#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef _Bool (*rv_get_away_fn)(const void *self);

typedef struct {
    void **slot;
    void *real;
    void *page;
    size_t page_size;
    int page_prot;
    uintptr_t caller;
    size_t caller_size;
    int patched;
} rv_hook;

static rv_get_away_fn rv_real_get_away;
static uintptr_t rv_caller_start, rv_caller_end;
static rv_hook *rv_live_hook;

/* The return address is still inside libapp_util's caller, because the PLT branch
 * does not overwrite x30 / the stack return address. */
__attribute__((noinline)) static _Bool rv_get_away_hook(const void *self) {
    uintptr_t back = (uintptr_t)__builtin_return_address(0);
    if (rv_caller_start && back >= rv_caller_start && back < rv_caller_end) return 0;
    return rv_real_get_away ? rv_real_get_away(self) : 0;
}

static int rv_set_why(char *why, size_t len, const char *text) {
    if (why && len) snprintf(why, len, "%s", text);
    return -1;
}

static uintptr_t rv_dyn_ptr(const ElfW(Dyn) *d, uintptr_t base) {
    uintptr_t v = (uintptr_t)d->d_un.d_ptr;
    return v && v < base ? v + base : v;
}

static size_t rv_sym_count(uintptr_t dt_hash, uintptr_t dt_gnu_hash) {
    if (dt_hash) return ((const uint32_t *)dt_hash)[1];
    if (!dt_gnu_hash) return 0;
    const uint32_t *gh = (const uint32_t *)dt_gnu_hash;
    uint32_t nbuckets = gh[0], symoffset = gh[1], bloom_size = gh[2];
    const ElfW(Addr) *bloom = (const ElfW(Addr) *)(gh + 4);
    const uint32_t *buckets = (const uint32_t *)(bloom + bloom_size);
    const uint32_t *chains = buckets + nbuckets;
    uint32_t top = 0;
    for (uint32_t i = 0; i < nbuckets; i++)
        if (buckets[i] > top) top = buckets[i];
    if (!top) return symoffset ? symoffset : 0;
    if (top < symoffset) return 0;
    size_t idx = top - symoffset;
    while (!(chains[idx] & 1)) idx++;
    return symoffset + idx + 1;
}

static const ElfW(Sym) *rv_find_sym(const ElfW(Sym) *symtab, const char *strtab, size_t count, const char *name,
                                    int defined) {
    for (size_t i = 0; i < count; i++) {
        const ElfW(Sym) *s = &symtab[i];
        if (strcmp(strtab + s->st_name, name)) continue;
        if (defined && (s->st_shndx == SHN_UNDEF || !s->st_value)) continue;
        return s;
    }
    return NULL;
}

static int rv_page_prot_of(void *addr, int fallback) {
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f) return fallback;
    char line[256];
    int prot = fallback;
    uintptr_t at = (uintptr_t)addr;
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

typedef struct {
    const char *lib;
    const char *import_sym;
    const char *caller_sym;
    rv_hook *out;
    char *why;
    size_t why_len;
    int matched;
    int result;
} rv_scan;

static int rv_scan_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    rv_scan *sc = data;
    if (sc->matched) return 1;
    const char *name = info->dlpi_name;
    size_t len = name ? strlen(name) : 0, want = strlen(sc->lib);
    if (len < want || strcmp(name + len - want, sc->lib) || (len > want && name[len - want - 1] != '/')) return 0;
    sc->matched = 1;
    const ElfW(Dyn) *dyn = NULL;
    for (unsigned i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC)
            dyn = (const ElfW(Dyn) *)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
    if (!dyn) {
        sc->result = rv_set_why(sc->why, sc->why_len, "libapp_util.so has no dynamic section");
        return 1;
    }
    uintptr_t base = info->dlpi_addr;
    const ElfW(Sym) *symtab = NULL;
    const char *strtab = NULL;
    const ElfW(Rela) *jmprel = NULL;
    size_t pltrelsz = 0;
    uintptr_t dt_hash = 0, dt_gnu_hash = 0;
    for (const ElfW(Dyn) *d = dyn; d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
        case DT_SYMTAB: symtab = (const ElfW(Sym) *)rv_dyn_ptr(d, base); break;
        case DT_STRTAB: strtab = (const char *)rv_dyn_ptr(d, base); break;
        case DT_JMPREL: jmprel = (const ElfW(Rela) *)rv_dyn_ptr(d, base); break;
        case DT_PLTRELSZ: pltrelsz = d->d_un.d_val; break;
        case DT_HASH: dt_hash = rv_dyn_ptr(d, base); break;
        case DT_GNU_HASH: dt_gnu_hash = rv_dyn_ptr(d, base); break;
        default: break;
        }
    }
    if (!symtab || !strtab) {
        sc->result = rv_set_why(sc->why, sc->why_len, "libapp_util.so symbol tables missing");
        return 1;
    }
    size_t count = rv_sym_count(dt_hash, dt_gnu_hash);
    if (!count) {
        sc->result = rv_set_why(sc->why, sc->why_len, "libapp_util.so symbol count unavailable");
        return 1;
    }
    if (!rv_find_sym(symtab, strtab, count, sc->import_sym, 0)) {
        sc->result = rv_set_why(sc->why, sc->why_len, "ProximityManager::getAway symbol missing");
        return 1;
    }
    const ElfW(Sym) *caller = rv_find_sym(symtab, strtab, count, sc->caller_sym, 1);
    if (!caller) {
        sc->result = rv_set_why(sc->why, sc->why_len, "VirtualLvManager::doSetVirtualLvState symbol missing");
        return 1;
    }
    if (!caller->st_size) {
        sc->result = rv_set_why(sc->why, sc->why_len, "VirtualLvManager::doSetVirtualLvState has no size");
        return 1;
    }
    if (!jmprel || !pltrelsz) {
        sc->result = rv_set_why(sc->why, sc->why_len, "ProximityManager::getAway import slot missing");
        return 1;
    }
    void **slot = NULL;
    for (size_t r = 0; r < pltrelsz / sizeof *jmprel; r++) {
        const ElfW(Sym) *s = &symtab[ELF64_R_SYM(jmprel[r].r_info)];
        if (strcmp(strtab + s->st_name, sc->import_sym)) continue;
        slot = (void **)(base + jmprel[r].r_offset);
        break;
    }
    if (!slot) {
        sc->result = rv_set_why(sc->why, sc->why_len, "ProximityManager::getAway import slot missing");
        return 1;
    }
    void *real = __atomic_load_n(slot, __ATOMIC_SEQ_CST);
    if (!real) {
        sc->result = rv_set_why(sc->why, sc->why_len, "ProximityManager::getAway import slot is empty");
        return 1;
    }
    uintptr_t start = base + caller->st_value;
    if (start + caller->st_size < start) {
        sc->result = rv_set_why(sc->why, sc->why_len, "VirtualLvManager::doSetVirtualLvState size overflows");
        return 1;
    }
    long pg = sysconf(_SC_PAGESIZE);
    if (pg <= 0) {
        sc->result = rv_set_why(sc->why, sc->why_len, "page size unavailable");
        return 1;
    }
    rv_hook *h = sc->out;
    *h = (rv_hook){0};
    void *page = (void *)((uintptr_t)slot & ~((uintptr_t)pg - 1));
    int prot = rv_page_prot_of(page, PROT_READ);
    if (mprotect(page, (size_t)pg, prot | PROT_WRITE)) {
        sc->result = rv_set_why(sc->why, sc->why_len, "import slot page is not writable");
        return 1;
    }
    h->slot = slot;
    h->real = real;
    h->page = page;
    h->page_size = (size_t)pg;
    h->page_prot = prot;
    h->caller = start;
    h->caller_size = caller->st_size;
    rv_real_get_away = (rv_get_away_fn)real;
    rv_caller_start = start;
    rv_caller_end = start + caller->st_size;
    __atomic_store_n(slot, (void *)rv_get_away_hook, __ATOMIC_SEQ_CST);
    if (mprotect(page, (size_t)pg, prot) || __atomic_load_n(slot, __ATOMIC_SEQ_CST) != (void *)rv_get_away_hook) {
        mprotect(page, (size_t)pg, prot | PROT_WRITE);
        __atomic_store_n(slot, real, __ATOMIC_SEQ_CST);
        mprotect(page, (size_t)pg, prot);
        rv_real_get_away = NULL;
        rv_caller_start = rv_caller_end = 0;
        *h = (rv_hook){0};
        sc->result = rv_set_why(sc->why, sc->why_len, "import slot protection could not be restored");
        return 1;
    }
    h->patched = 1;
    rv_live_hook = h;
    sc->result = 0;
    return 1;
}

static int rv_hook_install(rv_hook *h, const char *lib, const char *import_sym, const char *caller_sym, char *why,
                           size_t why_len) {
    if (why && why_len) why[0] = 0;
    if (!h) return rv_set_why(why, why_len, "no hook state");
    if (h->patched) return rv_set_why(why, why_len, "proximity hook already installed");
    rv_scan sc = {.lib = lib, .import_sym = import_sym, .caller_sym = caller_sym, .out = h, .why = why,
                  .why_len = why_len, .matched = 0, .result = -1};
    dl_iterate_phdr(rv_scan_cb, &sc);
    if (!sc.matched) return rv_set_why(why, why_len, "libapp_util.so not loaded");
    return sc.result;
}

static int rv_hook_restore(rv_hook *h) {
    if (!h || !h->patched) return 0;
    int bad = 0;
    if (h->slot && h->page) {
        if (mprotect(h->page, h->page_size, h->page_prot | PROT_WRITE)) bad = 1;
        __atomic_store_n(h->slot, h->real, __ATOMIC_SEQ_CST);
        if (mprotect(h->page, h->page_size, h->page_prot)) bad = 1;
        if (__atomic_load_n(h->slot, __ATOMIC_SEQ_CST) != h->real) bad = 1;
    } else {
        bad = 1;
    }
    rv_real_get_away = NULL;
    rv_caller_start = rv_caller_end = 0;
    if (rv_live_hook == h) rv_live_hook = NULL;
    h->patched = 0;
    return bad ? -1 : 0;
}

__attribute__((unused)) static void rv_hook_restore_live(void) {
    if (rv_live_hook && rv_live_hook->patched) rv_hook_restore(rv_live_hook);
}

#endif
