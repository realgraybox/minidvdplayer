/*
 * Copyright (C) 2026 M. Glargaard, aka graybox
 *
 * This software is provided "as-is", without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would
 *    be appreciated but is not required.
 *
 * 2. Altered source versions must be plainly marked as such, and must not
 *    be misrepresented as being the original software.
 *
 * 3. This notice may not be removed or altered from any source distribution.
 */
/*
 * mpeg12dec.h: MPEG-1 and MPEG-2 video decoder (ITU-T H.262 | ISO/IEC
 * 13818-2, and ISO/IEC 11172-2 as far as H.262 annex D.9 tells it apart).
 *
 * Written by Claude (Anthropic), independently from the standard; see
 * PROVENANCE-mpeg12.md.
 *
 *     m12_dec *d = m12_create();
 *     for (;;)
 *         switch (m12_next(d)) {
 *         case M12_MORE:     m12_feed(d, data, len, pts);     at the end of
 *                            the data m12_flush(d) instead
 *         case M12_SEQUENCE: look at m12_sequence(d)
 *         case M12_PICTURE:  m12_skip(d) if a B picture isn't wanted
 *         case M12_FRAME:    show m12_frame_get(d)
 *         case M12_END: case M12_ERROR: stop
 *         }
 *
 * Any input is safe. A decoder has no global state: several can be used at
 * once, each by one thread at a time.
 */
#ifndef MPEG12DEC_H
#define MPEG12DEC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct m12_dec m12_dec;

#define M12_NO_PTS (-1LL)

enum { M12_I = 1, M12_P, M12_B };                /* picture types */
enum { M12_BGRA32, M12_RGB565, M12_RGB555 };     /* for m12_to_rgb() */

/* What m12_next() found */
enum {
    M12_ERROR = -1,     /* out of memory */
    M12_MORE,           /* all data is used: call m12_feed() or m12_flush() */
    M12_SEQUENCE,       /* a sequence header, new or changed: m12_sequence() */
    M12_PICTURE,        /* a picture's headers are read, its slices are not:
                           m12_type(); m12_skip() leaves it undecoded. Comes
                           for each field picture of a pair. */
    M12_FRAME,          /* a frame to show, in display order: m12_frame_get() */
    M12_END             /* after m12_flush(): nothing is left */
};

typedef struct {
    int width, height;              /* as shown */
    int coded_width, coded_height;  /* whole macroblocks */
    int mpeg2;                      /* 0: MPEG-1 */
    int decodable;                  /* 0: no frames will come: 4:4:4, a
                                       scalable stream's upper layer, or more
                                       than 4096x2304 pixels */
    int fps_num, fps_den;           /* 0/1: unknown rate code */
    int par_num, par_den;           /* shape of a pixel, width : height; 1/1
                                       if not given */
    int byte_rate;                  /* 0: not given, or variable (MPEG-1). In
                                       MPEG-2 it is an upper bound */
    int chroma;                     /* 420, 422, 444 */
    int matrix;                     /* matrix_coefficients, 0: not given */
} m12_seq;

typedef struct {
    const uint8_t *plane[3];        /* Y, Cb, Cr; valid until the next call */
    int stride[3];
    int type;                       /* M12_I, _P, _B (of the first field) */
    int fields;                     /* how long it is shown, in fields: 2, 3,
                                       or 4, 6 (repeated frames) */
    int interlaced;                 /* two fields of different moments */
    int skipped;                    /* left out by m12_skip(): no new picture */
    int temporal_reference;
    int64_t pts;                    /* M12_NO_PTS if it had none */
} m12_frame;

m12_dec *m12_create(void);          /* NULL: no memory */
void m12_destroy(m12_dec *d);

/* Data in any pieces. pts belongs to the first picture that begins in this
 * piece (whose start code has its first byte there); if none begins, it is
 * dropped. data must stay as it is until m12_next() returns M12_MORE. */
void m12_feed(m12_dec *d, const uint8_t *data, int len, int64_t pts);
void m12_flush(m12_dec *d);         /* the end: gives out what is held back */
int  m12_next(m12_dec *d);

const m12_seq *m12_sequence(const m12_dec *d);
int  m12_type(const m12_dec *d);

/* After M12_PICTURE, for B pictures only: don't decode it. Its frame comes
 * all the same, marked. Called for the first of two field pictures it
 * covers both; for the second alone it does nothing. */
void m12_skip(m12_dec *d);

const m12_frame *m12_frame_get(const m12_dec *d);

/* After a jump: forget the pictures and unread data; keep_sequence: not the
 * sequence header and its matrices (a bare stream may have them only once) */
void m12_reset(m12_dec *d, int keep_sequence);

/* The shown part of a frame into RGB; stride in bytes. BGRA32 is in this
 * order in memory, the others are 16-bit numbers of the machine. */
void m12_to_rgb(const m12_dec *d, const m12_frame *f, uint8_t *dst,
                int stride, int format);

#ifdef __cplusplus
}
#endif

#endif
