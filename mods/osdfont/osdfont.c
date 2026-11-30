/*
 * osdfont — the flight OSD in a different typeface, by serving glyphs to the
 * Embedded Wizard bitmap font engine.
 *
 * The stock OSD faces (DuFontOSDFontSize22/26/32/38) are compiled-in bitmap resources.
 * The renderer asks its font engine for each glyph through exported functions, so this
 * mod interposes the three that describe and deliver a glyph and answers them from a
 * pre-rasterised atlas: an .ofa file with all four faces (mods/osdfont/gen_atlas.py builds
 * them, the bundled ones are INAV's GPL-3 24x36 set and Atkinson Hyperlegible, OFL):
 *
 *   EwFntGetGlyphMetrics   box/origin/advance of our glyph
 *   EwFntIsGlyphAvailable  yes, for the codepoints we have
 *   EwFntLoadGlyph         copy 8-bit coverage into the destination surface
 *
 * Everything else — other fonts, other codepoints, the metrics of the face itself, kerning —
 * is passed through to the stock engine, so a codepoint we do not ship keeps DJI's glyph and
 * `off` is byte-identical to stock. The renderer writes coverage into a single 8-bit plane
 * (pixel1, pitch1x, pitch1y); no compressed-font format is involved.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tg.h"

TG_MOD("osdfont");

/* ---- the .ofa atlas ---------------------------------------------------------- */

typedef struct {
    unsigned short code;
    short ox, oy;
    unsigned char w, h, advance, pad0, pad1, pad2;
    unsigned int off;
} ofa_glyph;

typedef struct {
    unsigned short ascent, descent, count;
    unsigned int rec_off, blob_off;
    const unsigned char *base;      /* start of the file, for blob_off -> data */
} ofa_face;

#define OFA_FACES 4
static const char *const FACE_NAMES[OFA_FACES] = {
    "DuFontOSDFontSize22", "DuFontOSDFontSize26", "DuFontOSDFontSize32", "DuFontOSDFontSize38",
};

static unsigned char *g_file;       /* the whole .ofa in memory */
static ofa_face g_face[OFA_FACES];
static int g_faces;

static unsigned short rd16(const unsigned char *p) { return (unsigned short)(p[0] | (p[1] << 8)); }
static unsigned int rd32(const unsigned char *p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static int load_file(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size < 8 + 16 * OFA_FACES) return -1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    unsigned char *buf = malloc((size_t)st.st_size);
    if (!buf) { close(fd); return -1; }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (got != (size_t)st.st_size) { free(buf); return -1; }
    if (memcmp(buf, "OFA1", 4) != 0 || rd16(buf + 4) != 1 || rd16(buf + 6) != OFA_FACES) {
        free(buf);
        return -1;
    }
    for (int i = 0; i < OFA_FACES; i++) {
        const unsigned char *h = buf + 8 + 16 * i;
        g_face[i].ascent = rd16(h);
        g_face[i].descent = rd16(h + 2);
        g_face[i].count = rd16(h + 4);
        g_face[i].rec_off = rd32(h + 8);
        g_face[i].blob_off = rd32(h + 12);
        g_face[i].base = buf;
        if (g_face[i].rec_off + 16u * g_face[i].count > got || g_face[i].blob_off > got) {
            free(buf);
            return -1;
        }
    }
    g_file = buf;
    return 0;
}

static const ofa_glyph *glyph_of(int face, unsigned short code) {
    const ofa_face *f = &g_face[face];
    unsigned lo = 0, hi = f->count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        const unsigned char *r = f->base + f->rec_off + 16 * mid;
        unsigned short c = rd16(r);
        if (c == code) return (const ofa_glyph *)r;
        if (c < code) lo = mid + 1; else hi = mid;
    }
    return 0;
}

#define MAX_OPEN 8
typedef struct {
    void *handle;
    int face;                       /* index into g_face, -1 when not ours */
} open_face;

typedef struct {                 /* the renderer's glyph destination */
    void *pixel1;
    int pitch1x, pitch1y;
    void *pixel2;
    int pitch2x, pitch2y;
    const unsigned *clut;
} ew_surface_memory;

static const tg_host *H;
static int g_sel[OFA_FACES];
static open_face g_open[MAX_OPEN];
static int g_nopen;
static unsigned g_served, g_fell_back;

static int face_of_handle(const void *handle) {
    for (int i = 0; i < g_nopen; i++)
        if (g_open[i].handle == handle) return g_open[i].face;
    return -1;
}

static void remember(void *handle, const char *name) {
    if (!handle || !name || g_nopen >= MAX_OPEN) return;
    for (int i = 0; i < g_nopen; i++)
        if (g_open[i].handle == handle) return;
    for (int i = 0; i < OFA_FACES; i++) {
        if (!g_sel[i] || strcmp(FACE_NAMES[i], name) != 0) continue;
        g_open[g_nopen].handle = handle;
        g_open[g_nopen].face = i;
        g_nopen++;
        TG_LOG(H, TG_INFO, "serving %s from the atlas (%u glyphs)", name, g_face[i].count);
        return;
    }
}

/* ---- the engine entry points ------------------------------------------------ */

__attribute__((visibility("default"))) unsigned long EwFntOpen(const void *res) {
    static unsigned long (*real)(const void *);
    if (!real) real = (unsigned long (*)(const void *))dlsym(RTLD_NEXT, "EwFntOpen");
    if (!real) return 0;
    unsigned long h = real(res);
    if (g_faces && h) {
        const unsigned *w = res;
        if (w && w[0] == 0x666e7464u) remember((void *)h, *(const char *const *)((const char *)res + 0x40));
    }
    return h;
}

__attribute__((visibility("default"))) int EwFntGetGlyphMetrics(void *handle, unsigned short code,
                                                                int *ox, int *oy, int *w, int *h,
                                                                int *advance) {
    static int (*real)(void *, unsigned short, int *, int *, int *, int *, int *);
    if (!real) real = (int (*)(void *, unsigned short, int *, int *, int *, int *, int *))dlsym(RTLD_NEXT, "EwFntGetGlyphMetrics");

    /* Layout stays exactly DJI's: our advance is the stock advance, and our ink is centred in the
     * stock ink box horizontally. Only the shapes change. Without this the text gets wider than
     * the space the OSD reserved for it and Embedded Wizard starts shrinking and redrawing. */
    int sox = 0, soy = 0, sw = 0, sh = 0, sadv = 0;
    int have_stock = real ? real(handle, code, &sox, &soy, &sw, &sh, &sadv) : 0;

    int face = face_of_handle(handle);
    if (face >= 0) {
        const ofa_glyph *g = glyph_of(face, code);
        if (g) {
            if (have_stock && sw > 0) {
                if (ox) *ox = sox + (sw - (int)g->w) / 2;
                if (advance) *advance = sadv;
            } else {
                if (ox) *ox = g->ox;
                if (advance) *advance = g->advance;
            }
            if (oy) *oy = g->oy;
            if (w) *w = g->w;
            if (h) *h = g->h;
            return 1;
        }
    }
    if (!have_stock) return 0;
    if (ox) *ox = sox;
    if (oy) *oy = soy;
    if (w) *w = sw;
    if (h) *h = sh;
    if (advance) *advance = sadv;
    return 1;
}

__attribute__((visibility("default"))) int EwFntIsGlyphAvailable(void *handle, unsigned short code) {
    static int (*real)(void *, unsigned short);
    if (!real) real = (int (*)(void *, unsigned short))dlsym(RTLD_NEXT, "EwFntIsGlyphAvailable");
    int face = face_of_handle(handle);
    if (face >= 0 && glyph_of(face, code)) return 1;
    return real ? real(handle, code) : 0;
}

__attribute__((visibility("default"))) int EwFntLoadGlyph(void *handle, unsigned short code,
                                                          void *memory) {
    static int (*real)(void *, unsigned short, void *);
    if (!real) real = (int (*)(void *, unsigned short, void *))dlsym(RTLD_NEXT, "EwFntLoadGlyph");
    int face = face_of_handle(handle);
    if (face >= 0 && memory) {
        const ofa_glyph *g = glyph_of(face, code);
        if (g && g->w && g->h) {
            const ew_surface_memory *m = memory;
            const unsigned char *src = g_face[face].base + g_face[face].blob_off + g->off;
            if (m->pixel1) {
                for (int y = 0; y < g->h; y++) {
                    unsigned char *dst = (unsigned char *)m->pixel1 + (long)y * m->pitch1y;
                    if (m->pitch1x == 1) {
                        memcpy(dst, src + (long)y * g->w, g->w);
                    } else {
                        for (int x = 0; x < g->w; x++) dst[(long)x * m->pitch1x] = src[(long)y * g->w + x];
                    }
                }
                if (!(++g_served & 511))
                    TG_LOG(H, TG_INFO, "glyphs served=%u, fell back=%u", g_served, g_fell_back);
                return 1;
            }
        }
        g_fell_back++;
    }
    return real ? real(handle, code, memory) : 0;
}

/* ---- lifecycle -------------------------------------------------------------- */

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;
    char v[64], dir[256], path[300];

    const char *file = NULL;
    if (H->cfg_get(NULL, "font", v, sizeof v) > 0) {
        if (!strcmp(v, "inav")) file = "assets/inav24.ofa";
        else if (!strcmp(v, "atkinson")) file = "assets/atkinson.ofa";
        else if (!strcmp(v, "uploaded")) file = "osd.ofa";      /* in the data folder */
    }
    if (!file) {
        TG_LOG(H, TG_INFO, "ready: DJI's own fonts (nothing served)");
        return 0;
    }

    int kind = strcmp(file, "osd.ofa") == 0 ? TG_PATH_KIND_DATA : TG_PATH_KIND_FILES;
    if (H->path(kind, NULL, dir, sizeof dir) < 0) {
        TG_LOG(H, TG_WARN, "no %s folder; DJI's fonts stay",
               kind == TG_PATH_KIND_DATA ? "data" : "files");
        return 0;
    }
    snprintf(path, sizeof path, "%s/%s", dir, file);
    if (load_file(path) != 0) {
        TG_LOG(H, TG_WARN, "%s: not a usable atlas; DJI's fonts stay", path);
        return 0;
    }
    g_faces = 1;
    for (int i = 0; i < OFA_FACES; i++) g_sel[i] = 1;
    TG_LOG(H, TG_INFO, "ready: %s (%u glyphs per face), OSD faces only", path, g_face[0].count);
    return 0;
}
