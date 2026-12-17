/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tgc.h"
#include "index.h"

const char *idx_label_context(const char *key) {
    if (!strcmp(key, "exec")) return TG_LABEL_EXEC;
    if (!strcmp(key, "lib")) return TG_LABEL_LIB;
    if (!strcmp(key, "file")) return TG_LABEL_FILE;
    if (!strcmp(key, "config")) return TG_LABEL_CONFIG;
    return NULL;
}

void idx_free(idx_t *x) {
    free(x->files);
    x->files = NULL;
}

const idx_file *idx_find(const idx_t *x, const char *relpath) {
    for (int i = 0; i < x->nfiles; i++)
        if (!strcmp(x->files[i].path, relpath)) return &x->files[i];
    return NULL;
}

void idx_dirname(const idx_t *x, char *out, int n) {
    snprintf(out, (size_t)n, "v%s-%s", x->version, x->id);
}

static int is_hex(const char *s, size_t len) {
    if (strlen(s) != len) return 0;
    for (; *s; s++)
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f'))) return 0;
    return 1;
}

static int radio_version(const char *version, const char *abi) {
    size_t n = strlen(abi);
    if (strncmp(version, abi, n) || version[n] != '.') return 0;
    const char *p = version + n + 1;
    for (int i = strchr(abi, '.') ? 1 : 2; i; --i) {
        size_t digits = strspn(p, "0123456789");
        if (!digits || (digits > 1 && *p == '0')) return 0;
        p += digits;
        if (i > 1 && *p++ != '.') return 0;
    }
    return !*p;
}

static int radio_set(const idx_t *x) {
    int manager = 0, client = 0;
    for (int i = 0; i < x->nmods; i++) {
        const idx_mod *m = &x->mods[i];
        if (!strcmp(m->id, "radiomanager")) {
            if (!radio_version(m->version, TG_RADIO_ABI_RADIOMANAGER)) return 0;
            manager = 1;
        } else if (!strcmp(m->id, "analog") || !strcmp(m->id, "foxhunt")) {
            if (!radio_version(m->version, !strcmp(m->id, "analog") ? TG_RADIO_ABI_ANALOG : TG_RADIO_ABI_FOXHUNT)) return 0;
            client = 1;
        }
    }
    if (!manager) return !client;
    const idx_file *bin = idx_find(x, "mods/" TG_TOOL_RADIO_MANAGER);
    if (!bin || !bin->size || bin->mode != 0755 || strcmp(bin->label, "exec")) return 0;
    const char *assets[] = { TG_FILE_RADIO_MANAGER_HOOK, TG_FILE_RADIO_MANAGER_CP };
    for (int i = 0; i < 2; ++i) {
        const idx_file *f = idx_find(x, assets[i]);
        if (!f || !f->size || f->mode != 0644 || strcmp(f->label, "file")) return 0;
    }
    for (int i = 0; i < x->npreload; ++i)
        if (!strncmp(x->preload[i], TG_FILE_RADIO_MANAGER_DIR "/", sizeof TG_FILE_RADIO_MANAGER_DIR)) return 0;
    return 1;
}

#define FAIL(...) do { snprintf(err, (size_t)errlen, __VA_ARGS__); goto bad; } while (0)

static int legacy_pair(const idx_t *x) {
    int analog = 0, foxhunt = 0;
    for (int i = 0; i < x->nmods; ++i) {
        const idx_mod *m = &x->mods[i];
        if (!strcmp(m->id, "radiomanager")) return 0;
        if (!strcmp(m->id, "analog")) analog = !strcmp(m->version, "0.4.0") && !strcmp(m->kind, "mod");
        if (!strcmp(m->id, "foxhunt")) foxhunt = !strcmp(m->version, "0.1.0") && !strcmp(m->kind, "mod");
    }
    return analog && foxhunt && !strcmp(x->rc, TG_FILE_BOOT_RC);
}

static int parse_index(idx_t *x, const char *path, char *err, int errlen, int legacy) {
    memset(x, 0, sizeof *x);
    x->files = calloc(IDX_MAX_FILES, sizeof(idx_file));
    if (!x->files) { snprintf(err, (size_t)errlen, "out of memory"); return -1; }
    FILE *f = fopen(path, "re");
    if (!f) { snprintf(err, (size_t)errlen, "cannot open index"); idx_free(x); return -1; }

    char line[1024];
    int lineno = 0, have_header = 0;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        size_t len = strlen(line);
        if (len == sizeof line - 1 && line[len - 1] != '\n') FAIL("line %d too long", lineno);
        if (len && line[len - 1] == '\n') line[--len] = 0;
        if (!len) continue;
        char *tok[8], *save = NULL, *s;
        int nt = 0;
        for (s = strtok_r(line, " ", &save); s && nt < 8; s = strtok_r(NULL, " ", &save)) tok[nt++] = s;
        if (s) FAIL("line %d: too many fields", lineno);
        if (!nt) continue;                      /* spaces only */

        if (!have_header) {
            if (nt != 2 || strcmp(tok[0], "tinkerglass-index") || atoi(tok[1]) != TG_INDEX_FORMAT)
                FAIL("not an index of format %d", TG_INDEX_FORMAT);
            have_header = 1;
            continue;
        }
        const char *t = tok[0];
        if (!strcmp(t, "version") && nt == 2) {
            if (!tgc_valid_token(tok[1], IDX_TOKEN - 1) || x->version[0]) FAIL("line %d: bad version", lineno);
            snprintf(x->version, sizeof x->version, "%s", tok[1]);
        } else if (!strcmp(t, "id") && nt == 2) {
            if (!is_hex(tok[1], 8) || x->id[0]) FAIL("line %d: bad id", lineno);
            snprintf(x->id, sizeof x->id, "%s", tok[1]);
        } else if (!strcmp(t, "sdk") && nt == 2) {
            if (x->sdk[0] || !tgc_valid_token(tok[1], IDX_TOKEN - 1)) FAIL("line %d: bad SDK version", lineno);
            snprintf(x->sdk, sizeof x->sdk, "%s", tok[1]);
        } else if (!strcmp(t, "file") && nt == 6) {
            if (x->nfiles >= IDX_MAX_FILES) FAIL("too many files");
            if (!tgc_valid_relpath(tok[1])) FAIL("line %d: bad path", lineno);
            if (idx_find(x, tok[1])) FAIL("line %d: duplicate path", lineno);
            char *end;
            unsigned long mode = strtoul(tok[2], &end, 8);
            if (*end || (mode & ~0755UL)) FAIL("line %d: bad mode", lineno);
            if (!idx_label_context(tok[3])) FAIL("line %d: bad label", lineno);
            if (!is_hex(tok[4], 64)) FAIL("line %d: bad sha256", lineno);
            long long size = strtoll(tok[5], &end, 10);
            if (*end || size < 0) FAIL("line %d: bad size", lineno);
            idx_file *fe = &x->files[x->nfiles++];
            snprintf(fe->path, sizeof fe->path, "%s", tok[1]);
            fe->mode = (unsigned)mode;
            snprintf(fe->label, sizeof fe->label, "%s", tok[3]);
            snprintf(fe->sha, sizeof fe->sha, "%s", tok[4]);
            fe->size = size;
        } else if (!strcmp(t, "preload") && nt == 2) {
            if (x->npreload >= IDX_MAX_PRELOAD) FAIL("too many preloads");
            snprintf(x->preload[x->npreload++], sizeof x->preload[0], "%s", tok[1]);
        } else if (!strcmp(t, "mod") && nt == 4) {
            if (x->nmods >= IDX_MAX_MODS) FAIL("too many mods");
            if (!tgc_valid_token(tok[1], IDX_TOKEN - 1) || !tgc_valid_token(tok[2], IDX_TOKEN - 1) ||
                !tgc_valid_token(tok[3], 15))
                FAIL("line %d: bad mod", lineno);
            for (int i = 0; i < x->nmods; i++)
                if (!strcmp(x->mods[i].id, tok[1])) FAIL("line %d: duplicate mod", lineno);
            idx_mod *m = &x->mods[x->nmods++];
            snprintf(m->id, sizeof m->id, "%s", tok[1]);
            snprintf(m->version, sizeof m->version, "%s", tok[2]);
            snprintf(m->kind, sizeof m->kind, "%s", tok[3]);
        } else if (!strcmp(t, "dir") && nt == 2) {
            if (x->ndirs >= IDX_MAX_MODS || !tgc_valid_token(tok[1], IDX_TOKEN - 1) || tok[1][0] == '.')
                FAIL("line %d: bad dir", lineno);
            snprintf(x->dirs[x->ndirs++], sizeof x->dirs[0], "%s", tok[1]);
        } else if ((!strcmp(t, "boot_rc") || !strcmp(t, "rc")) && nt == 2) {
            if (x->rc[0]) FAIL("line %d: duplicate boot_rc", lineno);
            snprintf(x->rc, sizeof x->rc, "%s", tok[1]);
        } else {
            FAIL("line %d: unknown record '%s'", lineno, t);
        }
    }
    fclose(f);
    f = NULL;
    if (!have_header) FAIL("empty index");
    if (!x->version[0] || !x->id[0]) FAIL("missing version or id");
    if (!x->sdk[0]) FAIL("missing SDK version");
    if (strcmp(x->sdk, legacy ? "1.3.0" : TG_SDK_VERSION)) FAIL("index SDK %s, runtime SDK %s", x->sdk, TG_SDK_VERSION);
    if (x->npreload < 1 || strcmp(x->preload[0], TG_FILE_LOADER)) FAIL("first preload must be the loader");
    for (int i = 0; i < x->npreload; i++)
        if (!idx_find(x, x->preload[i])) FAIL("preload %s not in files", x->preload[i]);
    if (!idx_find(x, TG_FILE_TGD)) FAIL("index lacks %s", TG_FILE_TGD);
    if (!(legacy ? legacy_pair(x) : radio_set(x))) FAIL("incompatible radio apps or incomplete radiomanager");
    if (x->rc[0] && !idx_find(x, x->rc)) FAIL("boot_rc %s not in files", x->rc);
    return 0;
bad:
    if (f) fclose(f);
    idx_free(x);
    return -1;
}

int idx_load(idx_t *x, const char *path, char *err, int errlen) {
    return parse_index(x, path, err, errlen, 0);
}

int idx_load_legacy_pair(idx_t *x, const char *path, char *err, int errlen) {
    return parse_index(x, path, err, errlen, 1);
}
