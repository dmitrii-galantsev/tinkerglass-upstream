// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef ANALOG_FIELDREC_H
#define ANALOG_FIELDREC_H
#include "picture.h"

#define FLD_MAGIC "TGFIELDS"
#define FLD_VERSION 1
#define FLD_FIELD_MAGIC 0x31444c46u
#define FLD_FLAG_LOWER 1
#define FLD_FLAG_CLEAR 2
#define FLD_W FIELD_W
#define FLD_CHROMA_W (FIELD_W / 2)
#define FLD_CHROMA_VSUB 2

typedef struct __attribute__((packed)) {
    char magic[8];
    uint32_t version, width, chroma_width, chroma_vsub;
    uint64_t start_wall_us, start_mono_us;
    uint32_t reserved[4];
} fld_file_t;

typedef struct __attribute__((packed)) {
    uint32_t magic, seq, lines, flags;
    uint64_t t_us;
    uint32_t torn, reserved;
} fld_field_t;
#define FLD_SLOT_BYTES (sizeof(fld_field_t) + FLD_W * FIELD_H * 3 / 2)

/* H.264 recording: the goggles' encoder turns each field, its lines interpolated to 480 (576 for PAL), into a picture
 * of an MP4 (hwenc.c) */
int hwenc_main(int argc, char **argv);
int fieldrec_open(const char *ctl, const char *dir, const char *own, const char *channel, int mhz);
void fieldrec_offer(const field_t *f, int clear);
void fieldrec_close(void);
/* Our own recording selected: the writer keeps the last fields and, for H.264, the encoder's process waiting */
enum { FIELDREC_OFF, FIELDREC_AVC, FIELDREC_RAW };
void fieldrec_arm(int mode);
#define HWENC_GO 0x544f4721u    /* the take's file follows with it (SCM_RIGHTS) */
int fieldrec_seconds(void);
int fieldrec_fallback(void);    /* the take asked for H.264 records raw fields */
#ifdef FIELD_REC_TEST
typedef struct { int recording; unsigned written, dropped, ring_max; int standby; } fieldrec_stats_t;
void fieldrec_stats(fieldrec_stats_t *s);
#endif
#endif
