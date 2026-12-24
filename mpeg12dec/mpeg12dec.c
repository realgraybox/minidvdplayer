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
 * mpeg12dec.c: MPEG-1 and MPEG-2 video decoder; see mpeg12dec.h.
 *
 * Written by Claude (Anthropic), independently from the standard; see
 * PROVENANCE-mpeg12.md. Numbers like (7.6.3.1) are clauses of ITU-T Rec.
 * H.262 (02/2000), "D.9.x" those of its list of differences to MPEG-1.
 * MPEG-1 is decoded as D.9.14 says: as MPEG-2 with certain parameters, but
 * for the differences listed there.
 *
 * How it works: the data is collected until a unit (a start code and what
 * follows it) is whole. Headers are read into d->pic and d->next_seq; they
 * take effect when the first unit after them comes. A slice is decoded in
 * one go: for each macroblock the prediction is written into the picture,
 * and the transformed blocks are added to it. Macroblocks no good slice
 * has given are taken from the frame before when the picture ends.
 */
#include <stdlib.h>
#include <string.h>
#include "mpeg12dec.h"

#define MAX_AREA   (4096 * 2304)    /* pixels of a frame */
#define MAX_UNIT   (4 << 20)        /* bytes from one start code to the next */
#define CHUNK      65536            /* data is taken in pieces of this size */
#define NO_CODE    0x100            /* unit "end of the data" */

/* start code values (Table 6-1) */
enum {
    SC_PICTURE = 0x00, SC_SLICE_FIRST = 0x01, SC_SLICE_LAST = 0xAF,
    SC_USER = 0xB2, SC_SEQUENCE = 0xB3, SC_EXTENSION = 0xB5,
    SC_SEQUENCE_END = 0xB7
};

/* extension_start_code_identifier (Table 6-2) */
enum {
    EXT_SEQUENCE = 1, EXT_DISPLAY = 2, EXT_MATRIX = 3, EXT_SCALABLE = 5,
    EXT_PICTURE = 8
};

enum { TOP = 1, BOTTOM = 2, FRAME = 3 };        /* Table 6-14 */

/* macroblock_type, as flags (Tables B.2 to B.4) */
enum { MB_QUANT = 1, MB_FWD = 2, MB_BWD = 4, MB_PATTERN = 8, MB_INTRA = 16 };

/* One code of the DCT coefficient tables */
typedef struct {
    uint8_t run, level, len;        /* len without the sign; 0: no such code */
} coef_code;
#define RUN_END    64               /* "End of Block" */
#define RUN_ESCAPE 65

/* B.14 or B.15: the codes that begin with six zeros by their first 16
 * bits (which are below 0x400), the others, of at most 8 bits, by those 8 */
typedef struct {
    coef_code low[0x400], high[0x100];
} coef_table;

/* What belongs to one picture (6.3.9, 6.3.10) */
typedef struct {
    int type, tref;
    int structure;                  /* TOP, BOTTOM, FRAME */
    int f_code[2][2];               /* [forward, backward][x, y] */
    int full_pel[2];                /* MPEG-1 */
    int dc_precision;               /* 0..3 */
    int top_first, repeat_first, progressive;
    int frame_only;                 /* frame_pred_frame_dct */
    int concealment, nonlinear, intra_vlc, alternate;
    int usable;                     /* its headers are complete */
    int64_t pts;
} picture;

/* A frame with its planes in one block of memory */
typedef struct {
    uint8_t *mem, *plane[3];
    int      ok;                    /* holds a picture */
} store;

struct m12_dec {
    /* data */
    const uint8_t *in;              /* the piece not taken yet */
    int       in_len, flushing;
    uint8_t  *buf;
    int       cap, beg, end, scan;  /* unit from beg; searched up to scan */
    int       state;                /* 0: before a start code, 1: its last
                                       byte is missing, 2: inside a unit */
    int       code;                 /* of the unit */
    int       unit_len;             /* it is whole: d->buf + d->beg */
    int       next_beg;             /* where the one after it goes on */
    int       have_unit;
    int64_t   base;                 /* position of buf[0] in the stream */
    struct { int64_t pos, pts, id; } piece[4];  /* the last pieces */
    int64_t   unit_piece, unit_pts; /* the piece the unit begins in */
    int64_t   used_piece;           /* whose first picture has begun */

    /* sequence */
    m12_seq   seq, next_seq;
    int       seq_ok, seq_wait;     /* wait: read, not in effect yet */
    int       header;               /* extensions belong to: SC_SEQUENCE,
                                       SC_PICTURE, or -1: to nothing */
    int       size_x, size_y, rate_code, aspect, bit_rate;  /* as coded */
    int       display_x, display_y;
    int       progressive_seq, scalable;
    uint8_t   seq_matrix[4][64];    /* of the sequence header */
    uint8_t   matrix[4][64];        /* w of Table 7-5; [v * 8 + u] */

    /* pictures */
    picture   pic;
    int       pic_wait, pic_open;   /* headers read; slices are decoded */
    int       second;               /* the second field of a frame */
    int       field_wait;           /* the first field's structure, or 0 */
    store     ref[2], bframe;       /* ref[0]: past, ref[1]: future */
    store    *cur;
    m12_frame info, held, out;      /* of cur; of ref[1]; to show */
    int       holding;              /* ref[1] has not been shown */
    int       mb_w, mb_h;           /* of the frame, in macroblocks */
    int       pic_mb_h;             /* of the picture: half for a field */
    int       stride[3], chroma_h;  /* lines of chroma in a macroblock */
    uint8_t  *done;                 /* the picture's macroblocks decoded */

    /* tables */
    uint8_t     scan_pos[2][64];    /* where the nth coefficient goes */
    coef_table  coef[2];            /* B.14, B.15 */
    uint16_t    t_addr[1 << 11], t_motion[1 << 10], t_cbp[1 << 9];
    uint16_t    t_dc[2][1 << 10], t_type[4][1 << 6];
};

/* ======================================================================
 * reading bits
 * ====================================================================== */

/* w holds the next n bits at its top. Past the end come zeros, counted in
 * past. After fill() at least 25 bits are there. */
typedef struct {
    const uint8_t *p, *end;
    uint32_t w;
    int n, past;
} bits;

static void bits_init(bits *b, const uint8_t *p, int len)
{
    b->p = p;
    b->end = p + len;
    b->w = 0;
    b->n = b->past = 0;
}

static void fill(bits *b)
{
    while (b->n <= 24) {
        if (b->p < b->end)
            b->w |= (uint32_t)*b->p++ << (24 - b->n);
        else
            b->past += 8;
        b->n += 8;
    }
}

#define SHOW(b, k) ((b)->w >> (32 - (k)))       /* 1 to 25 bits */
#define DROP(b, k) ((b)->w <<= (k), (b)->n -= (k))

static int get(bits *b, int k)      /* 1 to 25 bits */
{
    int v;
    fill(b);
    v = (int)SHOW(b, k);
    DROP(b, k);
    return v;
}

/* More was read than there is */
#define OVERRUN(b) ((b)->n < (b)->past)

/* ======================================================================
 * start codes (5.2.3, 6.2.1)
 * ====================================================================== */

/* The place of the next 00 00 01 at or after i, or -1 */
static int find_prefix(const uint8_t *b, int i, int end)
{
    while (i + 2 < end) {
        if (b[i + 2] > 1)
            i += 3;                 /* it can't begin at any of these */
        else if (b[i + 2] == 1 && b[i + 1] == 0 && b[i] == 0)
            return i;
        else
            i++;
    }
    return -1;
}

/* A new unit begins at i: which piece holds its first byte? */
static void unit_from(m12_dec *d, int i)
{
    int k = 0;
    while (k < 3 && d->piece[k].pos > d->base + i)
        k++;
    d->unit_piece = d->piece[k].id;
    d->unit_pts = d->piece[k].pts;
}

/* Get a whole unit. 1, or M12_MORE, or M12_ERROR. */
static int next_unit(m12_dec *d)
{
    if (d->unit_len >= 0) {         /* leave the one before */
        d->beg = d->next_beg;
        d->unit_len = -1;
        if (d->state == 1)
            unit_from(d, d->beg - 3);
    }
    for (;;) {
        int i, n;

        if (d->state == 1 && d->beg < d->end) {
            d->code = d->buf[d->beg++];
            d->state = 2;
            d->scan = d->beg;
        }
        if (d->state != 1) {
            i = find_prefix(d->buf, d->scan, d->end);
            if (i >= 0) {
                int whole = d->state == 2;
                d->unit_len = i - d->beg;
                d->next_beg = d->scan = i + 3;
                d->state = 1;
                if (whole)
                    return 1;       /* the next call goes on with this one */
                d->unit_len = -1;
                d->beg = d->next_beg;
                unit_from(d, i);
                continue;
            }
            d->scan = d->end - 2 > d->beg ? d->end - 2 : d->beg;
            /* nobody will read it, or it is too long to be true */
            if (d->state == 0 || d->code == SC_USER || d->code > SC_SEQUENCE_END ||
                d->scan - d->beg > MAX_UNIT)
                d->beg = d->scan;
        }

        /* more data */
        if (d->in_len == 0) {
            if (!d->flushing)
                return M12_MORE;
            if (d->state == 2) {
                d->state = 0;
                d->unit_len = d->end - d->beg;
                d->next_beg = d->scan = d->end;
                return 1;
            }
            d->state = 0;
            d->beg = d->scan = d->end;
            d->code = NO_CODE;
            d->unit_len = 0;
            d->next_beg = d->end;
            return 1;
        }
        if (d->beg > 0) {
            memmove(d->buf, d->buf + d->beg, (size_t)(d->end - d->beg));
            d->base += d->beg;
            d->end -= d->beg;
            d->scan -= d->beg;
            d->beg = 0;
        }
        n = d->in_len < CHUNK ? d->in_len : CHUNK;
        if (d->end + n > d->cap) {
            int cap = (d->end + n) * 2;
            uint8_t *t = realloc(d->buf, (size_t)cap);
            if (!t)
                return M12_ERROR;
            d->buf = t;
            d->cap = cap;
        }
        memcpy(d->buf + d->end, d->in, (size_t)n);
        d->end += n;
        d->in += n;
        d->in_len -= n;
    }
}

void m12_feed(m12_dec *d, const uint8_t *data, int len, int64_t pts)
{
    if (len <= 0)
        return;
    d->in = data;
    d->in_len = len;
    if (d->flushing) {              /* going on after the end */
        d->flushing = 0;
        d->have_unit = 0;
    }
    memmove(&d->piece[1], &d->piece[0], 3 * sizeof(d->piece[0]));
    d->piece[0].pos = d->base + d->end;
    d->piece[0].pts = pts;
    d->piece[0].id = d->piece[1].id + 1;
}

void m12_flush(m12_dec *d)
{
    d->flushing = 1;
}

/* ======================================================================
 * sequence headers (6.2.2, 6.3.3 to 6.3.6)
 * ====================================================================== */

/* Table 7-6, q_scale_type 1; for type 0 it is twice the code */
static const uint8_t scale_nonlinear[32] = {
     0,  1,  2,  3,  4,  5,  6,  7,  8, 10, 12, 14, 16, 18, 20, 22,
    24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112
};

/* The default matrix for intra blocks (6.3.11) */
static const uint8_t default_intra[64] = {
     8, 16, 19, 22, 26, 27, 29, 34,
    16, 16, 22, 24, 27, 29, 34, 37,
    19, 22, 26, 27, 29, 34, 34, 38,
    22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48,
    26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69,
    27, 29, 35, 38, 46, 56, 69, 83
};

/* Read a matrix if the next bit says so (6.3.11, 7.3.1). Zeros are
 * forbidden in it; the arithmetic can take them. */
static int read_matrix(const m12_dec *d, bits *b, uint8_t *m)
{
    int i;
    if (!get(b, 1))
        return 0;
    for (i = 0; i < 64; i++)
        m[d->scan_pos[0][i]] = (uint8_t)get(b, 8);
    return 1;
}

static void sequence_header(m12_dec *d, bits *b)
{
    int x = get(b, 12), y = get(b, 12);
    int aspect = get(b, 4), rate = get(b, 4), k;

    d->header = -1;
    if (x == 0 || y == 0 || d->unit_len < 8)
        return;                     /* forbidden, or cut off: not a header, but
                                       perhaps MPEG-4's, which has this code too */
    d->header = SC_SEQUENCE;
    d->seq_wait = 1;
    memset(&d->next_seq, 0, sizeof(d->next_seq));
    d->next_seq.chroma = 420;
    d->size_x = x;
    d->size_y = y;
    d->aspect = aspect;
    d->rate_code = rate;
    d->bit_rate = get(b, 18);
    d->display_x = d->display_y = 0;
    d->progressive_seq = 1;         /* MPEG-1: D.9.14 */
    d->scalable = 0;
    d->next_seq.fps_num = d->next_seq.fps_den = 1;  /* the extension's factors */
    get(b, 12);                     /* marker, vbv_buffer_size, constrained */

    memcpy(d->matrix[0], default_intra, 64);
    memset(d->matrix[1], 16, 64);
    read_matrix(d, b, d->matrix[0]);
    read_matrix(d, b, d->matrix[1]);
    for (k = 0; k < 2; k++)
        memcpy(d->matrix[k + 2], d->matrix[k], 64);
    memcpy(d->seq_matrix, d->matrix, sizeof(d->matrix));
}

static void sequence_extension(m12_dec *d, bits *b)
{
    static const int format[4] = { 0, 420, 422, 444 };  /* Table 6-5 */
    get(b, 8);                      /* profile and level */
    d->next_seq.mpeg2 = 1;
    d->progressive_seq = get(b, 1);
    d->next_seq.chroma = format[get(b, 2)];
    d->size_x |= get(b, 2) << 12;
    d->size_y |= get(b, 2) << 12;
    d->bit_rate |= get(b, 12) << 18;
    get(b, 10);                     /* marker, vbv size, low_delay */
    d->next_seq.fps_num = get(b, 2) + 1;
    d->next_seq.fps_den = get(b, 5) + 1;
}

static void display_extension(m12_dec *d, bits *b)
{
    get(b, 3);                      /* video_format */
    if (get(b, 1)) {
        get(b, 16);                 /* primaries, transfer */
        d->next_seq.matrix = get(b, 8);
        if (d->next_seq.matrix == 2)
            d->next_seq.matrix = 0; /* "unspecified" */
    }
    d->display_x = get(b, 14);
    get(b, 1);
    d->display_y = get(b, 14);
}

/* The numbers m12_seq gives, from the coded ones */
static void describe(m12_dec *d, m12_seq *s)
{
    /* Table 6-4. 9 to 13 are reserved; old encoders used them so. */
    static const uint16_t rate[14] = { 0, 24000, 24, 25, 30000, 30, 50, 60000, 60,
                                       15, 5, 10, 12, 15 };
    /* pel_aspect_ratio, height : width of a pixel in 1/10000 (D.9.8;
     * the values as ffprobe reports them, see PROVENANCE) */
    static const uint16_t pel[15] = {
        0, 10000, 6735, 7031, 7615, 8056, 8438, 8935, 9157, 9815,
        10255, 10695, 10950, 11575, 12015
    };
    int a, c;

    s->width = d->size_x;
    s->height = d->size_y;
    s->coded_width = (d->size_x + 15) / 16 * 16;
    s->coded_height = d->progressive_seq ? (d->size_y + 15) / 16 * 16
                                         : (d->size_y + 31) / 32 * 32;
    s->decodable = !d->scalable && (s->chroma == 420 || s->chroma == 422) &&
                   s->coded_width <= MAX_AREA / s->coded_height;

    if (d->rate_code >= 1 && d->rate_code <= 13) {
        s->fps_num *= rate[d->rate_code];
        s->fps_den *= rate[d->rate_code] >= 1000 ? 1001 : 1;
    } else {
        s->fps_num = 0;
        s->fps_den = 1;
    }

    /* 400 bits a second (6.3.3); all ones in MPEG-1: variable (D.9.11) */
    if ((!s->mpeg2 && d->bit_rate == 0x3FFFF) || d->bit_rate > 0x7FFFFFFF / 50)
        s->byte_rate = 0;
    else
        s->byte_rate = d->bit_rate * 50;

    s->par_num = s->par_den = 1;
    if (!s->mpeg2) {
        if (d->aspect >= 1 && d->aspect <= 14) {
            s->par_num = 10000;
            s->par_den = pel[d->aspect];
        }
    } else if (d->aspect >= 2 && d->aspect <= 4) {
        /* Table 6-3 gives the display's height : width */
        int w = d->aspect == 2 ? 4 : d->aspect == 3 ? 16 : 221;
        int h = d->aspect == 2 ? 3 : d->aspect == 3 ? 9 : 100;
        int x = d->size_x, y = d->size_y;
        if (d->display_x && d->display_y) {
            x = d->display_x;
            y = d->display_y;
        }
        s->par_num = w * y;
        s->par_den = h * x;
    }
    for (a = s->par_num, c = s->par_den; c; ) {     /* reduce it */
        int t = a % c;
        a = c;
        c = t;
    }
    s->par_num /= a;
    s->par_den /= a;
}

/* ======================================================================
 * picture headers (6.2.3, 6.3.9 to 6.3.11)
 * ====================================================================== */

static void picture_header(m12_dec *d, bits *b)
{
    picture *p = &d->pic;
    int s;

    memset(p, 0, sizeof(*p));
    p->tref = get(b, 10);
    p->type = get(b, 3);
    get(b, 16);                     /* vbv_delay */
    /* what D.9.14 says for MPEG-1; MPEG-2's extension replaces it */
    p->structure = FRAME;
    p->progressive = p->frame_only = 1;
    p->usable = !d->seq.mpeg2;
    for (s = 0; s < 2; s++)
        if (p->type == M12_B || (p->type == M12_P && s == 0)) {
            p->full_pel[s] = get(b, 1);
            p->f_code[s][0] = p->f_code[s][1] = get(b, 3);
        }
    if (p->type != 4 && (p->type < M12_I || p->type > M12_B)) {
        p->type = M12_B;            /* damaged: nothing will refer to it */
        p->usable = 0;
    }
    p->pts = M12_NO_PTS;
    if (d->unit_piece > d->used_piece) {
        d->used_piece = d->unit_piece;
        p->pts = d->unit_pts;
    }
    d->pic_wait = 1;
    d->header = SC_PICTURE;
}

static void picture_coding_extension(m12_dec *d, bits *b)
{
    picture *p = &d->pic;
    int k;

    if (!d->seq.mpeg2)
        return;
    for (k = 0; k < 4; k++)
        p->f_code[k >> 1][k & 1] = get(b, 4);
    p->full_pel[0] = p->full_pel[1] = 0;
    p->dc_precision = get(b, 2);
    p->structure = get(b, 2);
    p->top_first = get(b, 1);
    p->frame_only = get(b, 1);
    p->concealment = get(b, 1);
    p->nonlinear = get(b, 1);
    p->intra_vlc = get(b, 1);
    p->alternate = get(b, 1);
    p->repeat_first = get(b, 1);
    get(b, 1);                      /* chroma_420_type */
    p->progressive = get(b, 1);
    p->usable = p->structure != 0;
    if (!p->structure)
        p->structure = FRAME;
    if (p->structure != FRAME)
        p->frame_only = 0;
}

static void matrix_extension(m12_dec *d, bits *b)
{
    int k;
    for (k = 0; k < 4; k++)         /* luminance sets chrominance too */
        if (read_matrix(d, b, d->matrix[k]) && k < 2)
            memcpy(d->matrix[k + 2], d->matrix[k], 64);
}

/* 6.2.2.2.1; those not known or not needed are passed over */
static void extension(m12_dec *d, bits *b)
{
    int id = get(b, 4);
    if (d->header == SC_SEQUENCE) {
        if (id == EXT_SEQUENCE)
            sequence_extension(d, b);
        else if (id == EXT_DISPLAY)
            display_extension(d, b);
        else if (id == EXT_SCALABLE)
            d->scalable = 1;
    } else if (d->header == SC_PICTURE) {
        if (id == EXT_PICTURE)
            picture_coding_extension(d, b);
        else if (id == EXT_MATRIX && d->seq.mpeg2)
            matrix_extension(d, b);
    }
}

/* ======================================================================
 * code tables (annex B)
 *
 * In this form they are the text of the standard, checked against it by
 * tools/h262_tables.py. A code has a 1 put before it, which shows where it
 * begins: '0011' is 0x13. tables_init() makes the tables for lookup.
 * ====================================================================== */

/* Table B.1: macroblock_address_increment 1 to 33, macroblock_escape */
static const uint16_t code_addr[34] = {
    0x003, 0x00b, 0x00a, 0x013, 0x012, 0x023, 0x022, 0x087,
    0x086, 0x10b, 0x10a, 0x109, 0x108, 0x107, 0x106, 0x417,
    0x416, 0x415, 0x414, 0x413, 0x412, 0x823, 0x822, 0x821,
    0x820, 0x81f, 0x81e, 0x81d, 0x81c, 0x81b, 0x81a, 0x819,
    0x818, 0x808
};
#define ADDR_ESCAPE 34
#define ADDR_STUFFING 35            /* MPEG-1: '0000 0001 111' (D.9.2) */

/* Tables B.2, B.3, B.4: macroblock_type in I, P and B pictures */
static const struct { uint8_t code, flags; } code_type[3][11] = {
    {
        { 0x03, MB_INTRA },
        { 0x05, MB_INTRA | MB_QUANT }
    }, {
        { 0x03, MB_FWD | MB_PATTERN },
        { 0x05, MB_PATTERN },
        { 0x09, MB_FWD },
        { 0x23, MB_INTRA },
        { 0x22, MB_FWD | MB_PATTERN | MB_QUANT },
        { 0x21, MB_PATTERN | MB_QUANT },
        { 0x41, MB_INTRA | MB_QUANT }
    }, {
        { 0x06, MB_FWD | MB_BWD },
        { 0x07, MB_FWD | MB_BWD | MB_PATTERN },
        { 0x0a, MB_BWD },
        { 0x0b, MB_BWD | MB_PATTERN },
        { 0x12, MB_FWD },
        { 0x13, MB_FWD | MB_PATTERN },
        { 0x23, MB_INTRA },
        { 0x22, MB_FWD | MB_BWD | MB_PATTERN | MB_QUANT },
        { 0x43, MB_FWD | MB_PATTERN | MB_QUANT },
        { 0x42, MB_BWD | MB_PATTERN | MB_QUANT },
        { 0x41, MB_INTRA | MB_QUANT }
    }
};

/* Table B.9: coded_block_pattern 0 to 63 */
static const uint16_t code_cbp[64] = {
    0x201, 0x02b, 0x029, 0x04d, 0x01d, 0x097, 0x093, 0x11f,
    0x01c, 0x096, 0x092, 0x11e, 0x033, 0x11b, 0x117, 0x113,
    0x01b, 0x095, 0x091, 0x11d, 0x031, 0x119, 0x115, 0x111,
    0x04f, 0x10f, 0x10d, 0x203, 0x02f, 0x10b, 0x107, 0x207,
    0x01a, 0x094, 0x090, 0x11c, 0x04e, 0x10e, 0x10c, 0x202,
    0x030, 0x118, 0x114, 0x110, 0x02e, 0x10a, 0x106, 0x206,
    0x032, 0x11a, 0x116, 0x112, 0x02d, 0x109, 0x105, 0x205,
    0x02c, 0x108, 0x104, 0x204, 0x00f, 0x02a, 0x028, 0x04c
};

/* Table B.10: motion_code 0 to 16, without the sign, which is the last bit */
static const uint16_t code_motion[17] = {
    0x003, 0x005, 0x009, 0x011, 0x043, 0x085, 0x084, 0x083,
    0x20b, 0x20a, 0x209, 0x411, 0x410, 0x40f, 0x40e, 0x40d,
    0x40c
};

/* Tables B.12, B.13: dct_dc_size 0 to 11, luminance and chrominance */
static const uint16_t code_dc_y[12] = {
    0x00c, 0x004, 0x005, 0x00d, 0x00e, 0x01e, 0x03e, 0x07e,
    0x0fe, 0x1fe, 0x3fe, 0x3ff
};
static const uint16_t code_dc_c[12] = {
    0x004, 0x005, 0x006, 0x00e, 0x01e, 0x03e, 0x07e, 0x0fe,
    0x1fe, 0x3fe, 0x7fe, 0x7ff
};

/* Tables B.14 and B.15: code << 11 | run << 6 | level, without the sign.
 * First the codes both have, then those only B.14 or only B.15 has. "End of
 * Block", the escape and the first coefficient '1s' are dealt with apart. */
static const uint32_t code_both[72] = {
    0x00138c1, 0x0023941, 0x080e0c3, 0x0809103, 0x080f182, 0x080a9c2, 0x0808a02,
    0x080fc41, 0x080d481, 0x080ccc1, 0x080bd01, 0x080b541, 0x100b046, 0x100a847,
    0x100a085, 0x10098c4, 0x1009143, 0x1008a42, 0x1008282, 0x100fd81, 0x100f5c1,
    0x100ee01, 0x100e641, 0x100de81, 0x200f810, 0x200f011, 0x200e812, 0x200e013,
    0x200d814, 0x200d015, 0x200c816, 0x200c017, 0x200b818, 0x200b019, 0x200a81a,
    0x200a01b, 0x200981c, 0x200901d, 0x200881e, 0x200801f, 0x400c020, 0x400b821,
    0x400b022, 0x400a823, 0x400a024, 0x4009825, 0x4009026, 0x4008827, 0x4008028,
    0x400f848, 0x400f049, 0x400e84a, 0x400e04b, 0x400d84c, 0x400d04d, 0x400c84e,
    0x800984f, 0x8009050, 0x8008851, 0x8008052, 0x800a183, 0x800d2c2, 0x800cb02,
    0x800c342, 0x800bb82, 0x800b3c2, 0x800ac02, 0x800fec1, 0x800f701, 0x800ef41,
    0x800e781, 0x800dfc1
};
static const uint32_t code_zero[39] = {
    0x0003801, 0x0005841, 0x000a002, 0x000a881, 0x0012803, 0x0013101, 0x0023042,
    0x0022981, 0x00221c1, 0x0043004, 0x0042082, 0x0043a01, 0x0042a41, 0x0093005,
    0x0090806, 0x0092843, 0x00920c2, 0x0093a81, 0x0091ac1, 0x0091301, 0x0090341,
    0x0205007, 0x0206044, 0x0205883, 0x0207902, 0x0204942, 0x0207381, 0x0206bc1,
    0x0204401, 0x080e808, 0x080c009, 0x080980a, 0x080800b, 0x080d845, 0x080a084,
    0x100d00c, 0x100c80d, 0x100c00e, 0x100b80f
};
static const uint32_t code_one[39] = {
    0x0003001, 0x0005041, 0x0007002, 0x0012881, 0x000b803, 0x0023101, 0x0013042,
    0x0043181, 0x00421c1, 0x001e004, 0x0043882, 0x0042a01, 0x007c241, 0x001e805,
    0x0022806, 0x007c843, 0x00930c2, 0x007d281, 0x0090ac1, 0x0092b01, 0x0092341,
    0x0022007, 0x0093844, 0x00fe083, 0x00fe902, 0x0102142, 0x0102b81, 0x0103bc1,
    0x0206c01, 0x007d808, 0x007e009, 0x009180a, 0x009100b, 0x0090045, 0x0206084,
    0x00fd00c, 0x00fd80d, 0x00ff00e, 0x00ff80f
};

/* Figures 7-2 and 7-3: scan[alternate_scan][v][u] */
static const uint8_t scan_zigzag[64] = {
     0,  1,  5,  6, 14, 15, 27, 28,
     2,  4,  7, 13, 16, 26, 29, 42,
     3,  8, 12, 17, 25, 30, 41, 43,
     9, 11, 18, 24, 31, 40, 44, 53,
    10, 19, 23, 32, 39, 45, 52, 54,
    20, 22, 33, 38, 46, 51, 55, 60,
    21, 34, 37, 47, 50, 56, 59, 61,
    35, 36, 48, 49, 57, 58, 62, 63
};
static const uint8_t scan_alternate[64] = {
     0,  4,  6, 20, 22, 36, 38, 52,
     1,  5,  7, 21, 23, 37, 39, 53,
     2,  8, 19, 24, 34, 40, 50, 54,
     3,  9, 18, 25, 35, 41, 51, 55,
    10, 17, 26, 30, 42, 46, 56, 60,
    11, 16, 27, 31, 43, 47, 57, 61,
    12, 15, 28, 32, 44, 48, 58, 62,
    13, 14, 29, 33, 45, 49, 59, 63
};

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* The length of a code with the 1 before it; that 1 is taken off */
static int code_length(uint32_t *code)
{
    int n = 0;
    while (*code >> (n + 1))
        n++;
    *code -= (uint32_t)1 << n;
    return n;
}

/* Enter a code in a table looked up by the next width bits: value << 4 | length */
static void enter(uint16_t *t, int width, uint32_t code, int value)
{
    int n = code_length(&code), k;
    for (k = 0; k < 1 << (width - n); k++)
        t[(code << (width - n)) + k] = (uint16_t)(value << 4 | n);
}

static void enter_coef(coef_table *t, uint32_t code, int run, int level)
{
    int n = code_length(&code), width, k;
    coef_code *c;

    code <<= 16 - n;                /* as it stands in the next 16 bits */
    if (code < 0x400) {
        c = t->low + code;
        width = 16;
    } else {
        c = t->high + (code >> 8);
        width = 8;
    }
    for (k = 0; k < 1 << (width - n); k++) {
        c[k].run = (uint8_t)run;
        c[k].level = (uint8_t)level;
        c[k].len = (uint8_t)n;
    }
}

static void enter_coefs(coef_table *t, const uint32_t *c, int n)
{
    while (n-- > 0) {
        enter_coef(t, *c >> 11, (int)(*c >> 6 & 31), (int)(*c & 63));
        c++;
    }
}

static void tables_init(m12_dec *d)
{
    int i, k;

    for (i = 0; i < 64; i++) {
        d->scan_pos[0][scan_zigzag[i]] = (uint8_t)i;
        d->scan_pos[1][scan_alternate[i]] = (uint8_t)i;
    }
    for (i = 0; i < COUNT(code_addr); i++)
        enter(d->t_addr, 11, code_addr[i], i + 1);
    enter(d->t_addr, 11, 0x80f, ADDR_STUFFING);
    for (k = 0; k < 3; k++)
        for (i = 0; i < 11 && code_type[k][i].code; i++)
            enter(d->t_type[k + 1], 6, code_type[k][i].code, code_type[k][i].flags);
    for (i = 0; i < COUNT(code_cbp); i++)
        enter(d->t_cbp, 9, code_cbp[i], i);
    for (i = 0; i < COUNT(code_motion); i++)
        enter(d->t_motion, 10, code_motion[i], i);
    for (i = 0; i < 12; i++) {
        enter(d->t_dc[0], 10, code_dc_y[i], i);
        enter(d->t_dc[1], 10, code_dc_c[i], i);
    }
    for (k = 0; k < 2; k++) {
        enter_coefs(&d->coef[k], code_both, COUNT(code_both));
        enter_coef(&d->coef[k], 0x41, RUN_ESCAPE, 0);           /* '0000 01' */
    }
    enter_coefs(&d->coef[0], code_zero, COUNT(code_zero));
    enter_coef(&d->coef[0], 0x06, RUN_END, 0);                  /* '10' */
    enter_coefs(&d->coef[1], code_one, COUNT(code_one));
    enter_coef(&d->coef[1], 0x16, RUN_END, 0);                  /* '0110' */
}

/* ======================================================================
 * coefficients (7.2, 7.3, 7.4)
 * ====================================================================== */

/* What reading the blocks of a macroblock needs */
typedef struct {
    const coef_table *codes;
    const uint8_t *scan;
    int intra, mpeg2;
    int scale;                      /* quantiser_scale */
    int total;                      /* result: the sum of |F(u,v)| */
} block_mode;

/* The coefficients from the nth on, dequantised into F, which is all zero.
 * Returns where the last one stands in scan order, plus 1, or -1 if the
 * data is damaged. */
static int read_coefs(bits *src, block_mode *m, const uint8_t *W,
                      int16_t *F, int n)
{
    bits b = *src;
    int odd = F[0] & 1;             /* is the sum odd? (7.4.4) */
    int total = abs(F[0]) + 1;      /* 1: for mismatch control */

    if (n == 0) {
        fill(&b);
        if (b.w >> 31) {            /* '1s' comes first: run 0, level 1 */
            int v = 3 * W[0] * m->scale >> 5;
            if (!m->mpeg2 && v > 0)
                v = (v - 1) | 1;
            if (v > 2047)
                v = 2047;
            F[0] = (int16_t)(b.w >> 30 & 1 ? -v : v);
            odd = v & 1;
            total += v;
            DROP(&b, 2);
            n = 1;
        }
    }
    for (;;) {
        const coef_code *c;
        int level, minus, v, at;

        fill(&b);
        c = b.w >> 26 ? &m->codes->high[b.w >> 24] : &m->codes->low[b.w >> 16];
        if (c->run < RUN_END) {
            if (!c->len)
                return -1;
            n += c->run;
            level = c->level;
            DROP(&b, c->len);
            minus = (int)(b.w >> 31);
            DROP(&b, 1);
        } else if (c->run == RUN_END) {
            DROP(&b, c->len);
            break;
        } else {                    /* 7.2.2.3, Table B.16 */
            DROP(&b, 6);
            n += (int)SHOW(&b, 6);
            DROP(&b, 6);
            if (m->mpeg2) {
                level = (int)SHOW(&b, 12);
                DROP(&b, 12);
                minus = level >> 11;
                if (minus)
                    level = 4096 - level;
            } else {
                /* D.9.3: 8 bits for -127..127. The two values that leaves
                 * over, 0 and -128, say that 8 more bits follow, for a
                 * level above or below that range. */
                level = (int)SHOW(&b, 8);
                DROP(&b, 8);
                minus = level >> 7;
                if ((level & 127) == 0)
                    level = get(&b, 8);
                if (minus)
                    level = 256 - level;
            }
            if (level == 0)
                return -1;          /* forbidden */
        }
        if (n > 63)
            return -1;
        at = m->scan[n++];

        /* 7.4.2.3, on the absolute value */
        v = (2 * level + !m->intra) * W[at] * m->scale >> 5;
        if (!m->mpeg2 && v > 0)     /* D.9.1: an even one is made odd */
            v = (v - 1) | 1;
        if (v > 2047)               /* 7.4.3 */
            v = 2047 + minus;
        odd ^= v;
        total += v;
        F[at] = (int16_t)(minus ? -v : v);
    }
    if (m->mpeg2 && !(odd & 1))     /* 7.4.4, with its note 1 */
        F[63] ^= 1;
    m->total = total;
    *src = b;
    return n;
}

/* An intra block: its DC coefficient (7.2.1, 7.4.1), then the others */
static int read_intra(m12_dec *d, bits *b, block_mode *m, const uint8_t *W,
                      int16_t *F, int chroma, int *pred)
{
    int e, size, diff = 0, v;

    fill(b);
    e = d->t_dc[chroma][SHOW(b, 10)];
    size = e >> 4;
    if (!e)
        return -1;
    DROP(b, e & 15);
    if (size) {
        int half = 1 << (size - 1);
        diff = get(b, size);
        if (diff < half)
            diff = diff + 1 - 2 * half;
    }
    *pred += diff;
    v = *pred * (8 >> d->pic.dc_precision);
    if (v < -2048 || v > 2047) {    /* damaged */
        *pred -= diff;
        return -1;
    }
    F[0] = (int16_t)v;
    return read_coefs(b, m, W, F, 1);
}

/* ======================================================================
 * inverse DCT (7.5, annex A)
 *
 * Annex A's sum is separable: 8 rows and then 8 columns of
 *
 *     f(x) = 1/2 * sum over u of C(u) F(u) cos((2x + 1) u pi / 16)
 *
 * With ck = cos(k pi / 16), and C(0) = 1/sqrt(2) = c4, every factor is one
 * of c1..c7 with a sign. For 7 - x in place of x the cosine is the same for
 * even u and changes its sign for odd u; so f(x) and f(7 - x) are the sum
 * and the difference of an even part E(x) and an odd part O(x), x = 0..3:
 *
 *     E(0), E(3) = c4 (F0 + F4) +- (c2 F2 + c6 F6)
 *     E(1), E(2) = c4 (F0 - F4) +- (c6 F2 - c2 F6)
 *     O(0) = c1 F1 + c3 F3 + c5 F5 + c7 F7
 *     O(1) = c3 F1 - c7 F3 - c1 F5 - c5 F7
 *     O(2) = c5 F1 - c1 F3 + c7 F5 + c3 F7
 *     O(3) = c7 F1 - c5 F3 + c3 F5 - c1 F7
 *
 * These are done as they stand, in fixed point. Between rows and columns
 * the numbers keep some fraction bits, "keep". Rounding there decides how
 * exact the result is, but the columns must not overflow 32 bits:
 *
 *  - A column's sum is at most c1 T / 2, where T is the sum of all |F(u,v)|:
 *    no factor is above c1, and the rows have the 1/2. With T < 8192, as in
 *    nearly every block, keep = 7 is safe: c1 * 8192 / 2 * 2^(7 + COL_BITS)
 *    = 0.98 * 2^31.
 *  - For any block: |F| <= 2048, and the factors of one sum add up to at most
 *    2 c4 + c2 + c6 + c1 + c3 + c5 + c7 = 5.28, so keep = 4 is safe:
 *    2048 * 5.28 / 2 * 5.28 * 2^(4 + COL_BITS) = 0.87 * 2^31.
 * ====================================================================== */

#define ROW_BITS 15                 /* of the constants, for the rows */
#define COL_BITS 12                 /* for the columns */

#define FIX(c, bits) ((int32_t)((c) * (1 << (bits)) + 0.5))
#define C1 0.98078528040323044913   /* cos(pi / 16) */
#define C2 0.92387953251128675613
#define C3 0.83146961230254523708
#define C4 0.70710678118654752440
#define C5 0.55557023301960222474
#define C6 0.38268343236508977173
#define C7 0.19509032201612826785

/* E0..E3 and O0..O3 from F(0..7), read with F(u) */
#define TRANSFORM(F, B, half) do { \
        int32_t a = (F(0) + F(4)) * FIX(C4, B) + (half); \
        int32_t b = (F(0) - F(4)) * FIX(C4, B) + (half); \
        int32_t c = F(2) * FIX(C2, B) + F(6) * FIX(C6, B); \
        int32_t e = F(2) * FIX(C6, B) - F(6) * FIX(C2, B); \
        e0 = a + c; \
        e3 = a - c; \
        e1 = b + e; \
        e2 = b - e; \
        o0 = F(1) * FIX(C1, B) + F(3) * FIX(C3, B) + F(5) * FIX(C5, B) + F(7) * FIX(C7, B); \
        o1 = F(1) * FIX(C3, B) - F(3) * FIX(C7, B) - F(5) * FIX(C1, B) - F(7) * FIX(C5, B); \
        o2 = F(1) * FIX(C5, B) - F(3) * FIX(C1, B) + F(5) * FIX(C7, B) + F(7) * FIX(C3, B); \
        o3 = F(1) * FIX(C7, B) - F(3) * FIX(C5, B) + F(5) * FIX(C3, B) - F(7) * FIX(C1, B); \
    } while (0)

static int clip(int v)
{
    return v & ~255 ? (v < 0 ? 0 : 255) : v;
}

/* Transform F, add it to the picture (7.6.8) or, for an intra block, put it
 * there, and make F zero again */
static void idct(int16_t *F, uint8_t *dst, int stride, int intra, int total)
{
    const int keep = total < 8192 ? 7 : 4;
    const int row = ROW_BITS + 1 - keep, col = COL_BITS + 1 + keep;
    int32_t t[64], e0, e1, e2, e3, o0, o1, o2, o3;
    int i;

    for (i = 0; i < 8; i++) {
        const int16_t *r = F + 8 * i;
        int32_t *q = t + 8 * i;
        if (!(r[1] | r[2] | r[3] | r[4] | r[5] | r[6] | r[7])) {
            int32_t v = r[0] ? (r[0] * FIX(C4, ROW_BITS) + (1 << (row - 1))) >> row : 0;
            q[0] = q[1] = q[2] = q[3] = q[4] = q[5] = q[6] = q[7] = v;
            continue;
        }
#define R(u) r[u]
        TRANSFORM(R, ROW_BITS, 1 << (row - 1));
#undef R
        q[0] = (e0 + o0) >> row;
        q[7] = (e0 - o0) >> row;
        q[1] = (e1 + o1) >> row;
        q[6] = (e1 - o1) >> row;
        q[2] = (e2 + o2) >> row;
        q[5] = (e2 - o2) >> row;
        q[3] = (e3 + o3) >> row;
        q[4] = (e3 - o3) >> row;
    }
    memset(F, 0, 64 * sizeof(*F));
    for (i = 0; i < 8; i++) {
        const int32_t *r = t + i;
        uint8_t *q = dst + i;
        int f[8], k;
#define R(u) r[8 * (u)]
        TRANSFORM(R, COL_BITS, 1 << (col - 1));
#undef R
        f[0] = (e0 + o0) >> col;
        f[7] = (e0 - o0) >> col;
        f[1] = (e1 + o1) >> col;
        f[6] = (e1 - o1) >> col;
        f[2] = (e2 + o2) >> col;
        f[5] = (e2 - o2) >> col;
        f[3] = (e3 + o3) >> col;
        f[4] = (e3 - o3) >> col;
        if (intra)
            for (k = 0; k < 8; k++, q += stride)
                *q = (uint8_t)clip(f[k]);
        else
            for (k = 0; k < 8; k++, q += stride)
                *q = (uint8_t)clip(*q + f[k]);
    }
}

/* A block with F(0,0) alone, and perhaps the 1 that mismatch control put in
 * F(7,7). That changes no sample by more than c7^2 .. c1^2 / 4 < 0.241, so
 * it can't matter if F(0,0) / 8 is within 0.25 of a whole number. */
static int flat(const int16_t *F, int n)
{
    return n <= 1 && (!F[63] || ((F[0] + 2) & 7) <= 4);
}

static void add_flat(int16_t *F, uint8_t *dst, int stride, int intra)
{
    int v = (F[0] + 4) >> 3, x, y;
    F[0] = F[63] = 0;
    for (y = 0; y < 8; y++, dst += stride)
        if (intra)
            memset(dst, clip(v), 8);
        else
            for (x = 0; x < 8; x++)
                dst[x] = (uint8_t)clip(dst[x] + v);
}

/* ======================================================================
 * prediction (7.6.4 to 7.6.7)
 * ====================================================================== */

/* Four samples at once, in the bytes of a word; their order doesn't matter */
static uint32_t load(const uint8_t *p)
{
    uint32_t w;
    memcpy(&w, p, 4);
    return w;
}

/* (a + b + 1) >> 1 in each byte. a + b = 2 (a | b) - (a ^ b), so this is
 * (a | b) - ((a ^ b) >> 1); the mask keeps bits from the byte next to it. */
static uint32_t mean2(uint32_t a, uint32_t b)
{
    return (a | b) - ((a ^ b) >> 1 & 0x7f7f7f7f);
}

/* (a + b + c + e + 2) >> 2 in each byte: the upper six bits and the lower
 * two are added apart, the lower ones with the rounding */
static uint32_t mean4(uint32_t a, uint32_t b, uint32_t c, uint32_t e)
{
    const uint32_t two = 0x03030303, six = 0x3f3f3f3f;
    return (a >> 2 & six) + (b >> 2 & six) + (c >> 2 & six) + (e >> 2 & six) +
           (((a & two) + (b & two) + (c & two) + (e & two) + 0x02020202) >> 2 & two);
}

/* Copy a block of w x h samples from src (w: 8 or 16), half a sample further
 * right (hx) or down (hy) (7.6.4); mix: the mean with what is in dst (7.6.7) */
static void block(uint8_t *dst, const uint8_t *src, int stride, int w, int h,
                  int hx, int hy, int mix)
{
    int x;
    for (; h > 0; h--, dst += stride, src += stride)
        for (x = 0; x < w; x += 4) {
            const uint8_t *p = src + x;
            uint32_t v = load(p);
            if (hx && hy)
                v = mean4(v, load(p + 1), load(p + stride), load(p + stride + 1));
            else if (hx)
                v = mean2(v, load(p + 1));
            else if (hy)
                v = mean2(v, load(p + stride));
            if (mix)
                v = mean2(v, load(dst + x));
            memcpy(dst + x, &v, 4);
        }
}

/* Where a prediction comes from and goes to: whole frames, or a field of each */
typedef struct {
    int field;                      /* 0: frame, 1: fields */
    int from, to;                   /* the fields: 0 top, 1 bottom */
} lines;

/* Predict the part of a macroblock at column mx (in macroblocks) and line y
 * (of the frame or field), h lines high, for all three components. v: the
 * vector in half samples, for luminance (7.6.3.7: v is halved for
 * chrominance, truncated toward zero).
 * A vector must not point outside the picture (7.6.3.8); in a damaged stream
 * it is held at the edge. */
static void predict(const m12_dec *d, const store *ref, lines l, int mx, int y,
                    int h, const int *v, int mix)
{
    int p, vx = v[0], vy = v[1], x = mx * 16, w = 16;
    int wide = d->mb_w * 16, high = d->mb_h * 16 >> l.field;

    for (p = 0; p < 3; p++) {
        int st = d->stride[p], px, py;
        const uint8_t *src = ref->plane[p] + l.from * st;
        uint8_t *dst = d->cur->plane[p] + l.to * st;

        if (p == 1) {
            x /= 2, w /= 2, wide /= 2;
            vx /= 2;
            if (d->chroma_h == 8) {
                y /= 2, h /= 2, high /= 2;
                vy /= 2;
            }
        }
        px = 2 * x + vx;
        py = 2 * y + vy;
        if (px < 0)
            px = 0;
        if (px > 2 * (wide - w))
            px = 2 * (wide - w);
        if (py < 0)
            py = 0;
        if (py > 2 * (high - h))
            py = 2 * (high - h);
        st <<= l.field;
        block(dst + y * st + x, src + (py >> 1) * st + (px >> 1), st, w, h,
              px & 1, py & 1, mix);
    }
}

/* ======================================================================
 * slices and macroblocks (6.2.4, 6.2.5, 6.3.16, 6.3.17)
 * ====================================================================== */

enum { BY_FIELD = 1, BY_FRAME = 2, BY_HALVES = 2, DUAL_PRIME = 3 };

/* The state of a slice */
typedef struct {
    bits b;
    block_mode mode;
    int dc[3];                      /* dct_dc_pred */
    int pmv[2][2][2];               /* PMV[r][s][t] (Table 7-7) */
    int mv[2][2][2];                /* vector'[r][s][t] */
    int select[2][2];               /* motion_vertical_field_select[r][s] */
    int dmv[2];
    int dir;                        /* the last macroblock's MB_FWD, MB_BWD */
} slice;

static void set_scale(const m12_dec *d, slice *s, int code)
{
    s->mode.scale = d->pic.nonlinear ? scale_nonlinear[code] : 2 * code;
}

static void reset_dc(const m12_dec *d, slice *s)    /* Table 7-2 */
{
    s->dc[0] = s->dc[1] = s->dc[2] = 128 << d->pic.dc_precision;
}

/* motion_vector(r, s) (6.2.5.2.1, 7.6.3.1). halved: a field's vector in a
 * frame picture, whose vertical predictor is in lines of the frame. */
static int read_vector(const m12_dec *d, slice *s, int r, int dir, int halved,
                       int dual)
{
    int t;
    for (t = 0; t < 2; t++) {
        bits *b = &s->b;
        int r_size = d->pic.f_code[dir][t] - 1, delta, e, *pmv = &s->pmv[r][dir][t], v;

        if (r_size < 0 || r_size > 8)
            return -1;              /* forbidden, or said to be unused */
        fill(b);
        e = d->t_motion[SHOW(b, 10)];
        if (!e)
            return -1;
        DROP(b, e & 15);
        delta = e >> 4;
        if (delta) {
            int minus = (int)SHOW(b, 1);
            DROP(b, 1);
            if (r_size) {
                delta = ((delta - 1) << r_size) + (int)SHOW(b, r_size) + 1;
                DROP(b, r_size);
            }
            if (minus)
                delta = -delta;
        }
        if (dual) {                 /* Table B.11 */
            s->dmv[t] = 0;
            if (get(b, 1))
                s->dmv[t] = get(b, 1) ? -1 : 1;
        }
        v = (halved && t ? *pmv >> 1 : *pmv) + delta;
        if (v < -(16 << r_size))
            v += 32 << r_size;
        if (v > (16 << r_size) - 1)
            v -= 32 << r_size;
        s->mv[r][dir][t] = v;
        *pmv = halved && t ? v * 2 : v;
    }
    return 0;
}

/* motion_vectors(s) (6.2.5.2) and the predictors after it (7.6.3.3) */
static int read_vectors(const m12_dec *d, slice *s, int dir, int type)
{
    int frame = d->pic.structure == FRAME;
    int two = frame ? type == BY_FIELD : type == BY_HALVES;
    int by_field = !(frame && type == BY_FRAME), r;

    for (r = 0; r <= two; r++) {
        if (two || (by_field && type != DUAL_PRIME))
            s->select[r][dir] = get(&s->b, 1);
        if (read_vector(d, s, r, dir, frame && by_field, type == DUAL_PRIME) < 0)
            return -1;
    }
    if (!two)
        memcpy(s->pmv[1][dir], s->pmv[0][dir], sizeof(s->pmv[0][dir]));
    return 0;
}

/* The vector for the field of the other parity (7.6.3.6). m: how many field
 * periods it is away; e: Table 7-12. */
static void dual_vector(const slice *s, int m, int e, int *v)
{
    int t;
    for (t = 0; t < 2; t++) {
        int a = s->mv[0][0][t] * m;
        v[t] = ((a + (a > 0)) >> 1) + s->dmv[t];    /* "//2" */
    }
    v[1] += e;
}

/* The prediction of a whole macroblock (Tables 7-13, 7-14) */
static void predict_mb(const m12_dec *d, const slice *s, int mx, int my, int dirs,
                       int type)
{
    const picture *p = &d->pic;
    int mix = 0, dir, r, k;
    lines l;

    for (dir = 0; dir < 2; dir++) {
        const store *ref = &d->ref[dir];
        int v[2][2][2];

        if (!(dirs & (dir ? MB_BWD : MB_FWD)))
            continue;
        memcpy(v, s->mv, sizeof(v));
        if (p->full_pel[dir]) {     /* D.9.7 */
            v[0][dir][0] *= 2;
            v[0][dir][1] *= 2;
        }
        if (p->structure == FRAME) {
            if (type == BY_FRAME) {
                l.field = l.from = l.to = 0;
                predict(d, ref, l, mx, my * 16, 16, v[0][dir], mix);
            } else {
                l.field = 1;
                for (r = 0; r < 2; r++) {
                    l.to = r;
                    if (type == BY_FIELD) {
                        l.from = s->select[r][dir];
                        predict(d, ref, l, mx, my * 8, 8, v[r][dir], mix);
                    } else {
                        int w[2];   /* Table 7-11: 1 or 3 */
                        dual_vector(s, r == !p->top_first ? 1 : 3, r ? 1 : -1, w);
                        l.from = r;
                        predict(d, ref, l, mx, my * 8, 8, v[0][dir], 0);
                        l.from = !r;
                        predict(d, ref, l, mx, my * 8, 8, w, 1);
                    }
                }
            }
        } else {
            int bottom = p->structure == BOTTOM;
            /* The second field of an I or P frame has the first one, just
             * decoded, as its reference of the other parity (7.6.2.1) */
            const store *of[2];
            of[bottom] = ref;
            of[!bottom] = d->second && p->type != M12_B ? d->cur : ref;
            l.field = 1;
            l.to = bottom;
            if (type == DUAL_PRIME) {
                int w[2];
                dual_vector(s, 1, bottom ? 1 : -1, w);
                l.from = bottom;
                predict(d, of[bottom], l, mx, my * 16, 16, v[0][dir], 0);
                l.from = !bottom;
                predict(d, of[!bottom], l, mx, my * 16, 16, w, 1);
            } else {
                int halves = type == BY_HALVES;
                for (k = 0; k <= halves; k++) {
                    l.from = s->select[k][dir];
                    predict(d, of[l.from], l, mx, my * 16 + 8 * k, 16 >> halves,
                            v[k][dir], mix);
                }
            }
        }
        mix = 1;
    }
}

/* A skipped macroblock (7.6.6). 0 if there can't be one here. */
static int skipped(const m12_dec *d, slice *s, int mx, int my)
{
    int frame = d->pic.structure == FRAME;
    if (d->pic.type == M12_P) {
        memset(s->pmv, 0, sizeof(s->pmv));
        s->dir = MB_FWD;
    } else if (d->pic.type != M12_B || !s->dir) {
        return 0;
    }
    reset_dc(d, s);
    memcpy(s->mv[0], s->pmv[0], sizeof(s->mv[0]));
    s->select[0][0] = s->select[0][1] = d->pic.structure == BOTTOM;
    predict_mb(d, s, mx, my, s->dir, frame ? BY_FRAME : BY_FIELD);
    return 1;
}

/* A macroblock after its address (6.2.5). -1: damaged */
static int macroblock(m12_dec *d, slice *s, int mx, int my)
{
    const picture *p = &d->pic;
    bits *b = &s->b;
    int frame = p->structure == FRAME;
    int e, flags, type = frame ? BY_FRAME : BY_FIELD, field_dct = 0;
    int cbp, blocks = d->chroma_h == 8 ? 6 : 8, i, dir;
    int16_t F[64];

    /* macroblock_modes() (6.2.5.1, 6.3.17.1) */
    fill(b);
    e = d->t_type[p->type][SHOW(b, 6)];
    if (!e)
        return -1;
    DROP(b, e & 15);
    flags = e >> 4;
    if (flags & (MB_FWD | MB_BWD) && !(frame && p->frame_only)) {
        type = get(b, 2);           /* Tables 6-17, 6-18 */
        if (type == 0 || (type == DUAL_PRIME && p->type != M12_P))
            return -1;
    }
    if (frame && !p->frame_only && flags & (MB_INTRA | MB_PATTERN))
        field_dct = get(b, 1);
    if (flags & MB_QUANT) {
        e = get(b, 5);
        if (!e)
            return -1;
        set_scale(d, s, e);
    }

    if (flags & MB_INTRA) {
        if (p->concealment) {       /* 7.6.3.9: read, not used */
            if (read_vectors(d, s, 0, type) < 0)
                return -1;
            get(b, 1);
        } else {
            memset(s->pmv, 0, sizeof(s->pmv));
        }
        s->dir = 0;
        cbp = 0xff;
    } else {
        reset_dc(d, s);
        for (dir = 0; dir < 2; dir++)
            if (flags & (dir ? MB_BWD : MB_FWD) && read_vectors(d, s, dir, type) < 0)
                return -1;
        s->dir = flags & (MB_FWD | MB_BWD);
        if (!s->dir) {              /* 7.6.3.5; in P pictures only */
            memset(s->pmv, 0, sizeof(s->pmv));
            memset(s->mv, 0, sizeof(s->mv));
            s->select[0][0] = p->structure == BOTTOM;
            s->dir = MB_FWD;
        }
        predict_mb(d, s, mx, my, s->dir, type);
        cbp = 0;
        if (flags & MB_PATTERN) {   /* 6.3.17.4: block 0 is the top bit */
            fill(b);
            e = d->t_cbp[SHOW(b, 9)];
            if (!e)
                return -1;
            DROP(b, e & 15);
            cbp = e >> 4 << 2;
            if (blocks == 8)
                cbp |= get(b, 2);
        }
    }

    s->mode.intra = !!(flags & MB_INTRA);
    s->mode.codes = &d->coef[s->mode.intra && p->intra_vlc];
    if (cbp)
        memset(F, 0, sizeof(F));
    for (i = 0; i < blocks; i++) {
        int cc = i < 4 ? 0 : 1 + (i & 1);       /* Table 7-1 */
        int st = d->stride[cc], n, row;
        const uint8_t *W = d->matrix[!s->mode.intra + (cc && blocks == 8 ? 2 : 0)];
        uint8_t *dst;

        if (!(cbp & 0x80 >> i))
            continue;
        n = s->mode.intra ? read_intra(d, b, &s->mode, W, F, !!cc, &s->dc[cc])
                          : read_coefs(b, &s->mode, W, F, 0);
        if (n < 0)
            return -1;

        /* its place (6.1.3) */
        dst = d->cur->plane[cc];
        if (!frame) {
            dst += p->structure == BOTTOM ? st : 0;
            st *= 2;
        }
        if (cc) {
            dst += my * d->chroma_h * st + mx * 8;
            row = i >> 1 & 1;       /* 4:2:2: blocks 6 and 7 are the lower */
            if (blocks == 6)
                row = 0;
        } else {
            dst += my * 16 * st + mx * 16 + 8 * (i & 1);
            row = i >> 1;
        }
        if (field_dct && (!cc || blocks == 8)) {
            dst += row * st;
            st *= 2;
        } else {
            dst += row * 8 * st;
        }
        if (flat(F, n))
            add_flat(F, dst, st, s->mode.intra);
        else
            idct(F, dst, st, s->mode.intra, s->mode.total);
    }
    return OVERRUN(b) ? -1 : 0;
}

/* A slice: everything up to where it ends or is damaged */
static void decode_slice(m12_dec *d, const uint8_t *data, int len)
{
    slice s;
    int row = d->code - 1, address, e, first = 1, count = d->mb_w * d->pic_mb_h;

    memset(&s, 0, sizeof(s));
    bits_init(&s.b, data, len);
    if (d->seq.mpeg2 && d->seq.height > 2800)
        row = (get(&s.b, 3) << 7) + d->code - 1;
    if (row >= d->pic_mb_h)
        return;
    e = get(&s.b, 5);
    if (!e)
        return;
    set_scale(d, &s, e);
    while (get(&s.b, 1)) {          /* slice_extension_flag and what follows */
        get(&s.b, 8);               /* have the form of extra_information */
        if (OVERRUN(&s.b))
            return;
    }
    s.mode.mpeg2 = d->seq.mpeg2;
    s.mode.scan = d->scan_pos[d->pic.alternate];
    reset_dc(d, &s);

    address = row * d->mb_w - 1;
    do {
        int increment = 0, k;
        for (;;) {                  /* Table B.1, 6.3.17 */
            fill(&s.b);
            e = d->t_addr[SHOW(&s.b, 11)];
            if (!e)
                return;
            DROP(&s.b, e & 15);
            k = e >> 4;
            if (k == ADDR_ESCAPE)
                increment += 33;
            else if (k != ADDR_STUFFING)
                break;
            else if (d->seq.mpeg2)
                return;
            if (increment > count)
                return;
        }
        increment += k;
        if (increment >= count - address)
            return;                 /* outside the picture */
        for (k = 1; k < increment && !first; k++) {
            int a = address + k;
            if (skipped(d, &s, a % d->mb_w, a / d->mb_w))
                d->done[a] = 1;
        }
        if (increment > 1)
            reset_dc(d, &s);        /* 7.2.1 */
        first = 0;
        address += increment;
        if (macroblock(d, &s, address % d->mb_w, address / d->mb_w) < 0) {
            d->done[address] = 0;
            return;
        }
        d->done[address] = 1;
        fill(&s.b);
    } while (SHOW(&s.b, 23));       /* 6.2.4 */
}

/* ======================================================================
 * pictures, their pairs and their order (6.1.1.11, 6.3.10, 7.1, 7.12)
 * ====================================================================== */

static size_t luma_size(const m12_dec *d)
{
    return (size_t)d->stride[0] * d->mb_h * 16;
}

static size_t store_size(const m12_dec *d)
{
    return luma_size(d) + 2 * (size_t)d->stride[1] * d->mb_h * d->chroma_h;
}

static void store_black(const m12_dec *d, store *s)
{
    memset(s->mem, 16, luma_size(d));
    memset(s->plane[1], 128, store_size(d) - luma_size(d));
}

static int store_alloc(const m12_dec *d, store *s)
{
    free(s->mem);
    s->ok = 0;
    s->mem = malloc(store_size(d));
    if (!s->mem)
        return -1;
    s->plane[0] = s->mem;
    s->plane[1] = s->mem + luma_size(d);
    s->plane[2] = s->plane[1] + (size_t)d->stride[1] * d->mb_h * d->chroma_h;
    store_black(d, s);
    return 0;
}

static void store_free(store *s)
{
    free(s->mem);
    memset(s, 0, sizeof(*s));
}

/* Give out a frame */
static void show(m12_dec *d, const m12_frame *info, const store *s)
{
    int k;
    d->out = *info;
    for (k = 0; k < 3; k++) {
        d->out.plane[k] = s->plane[k];
        d->out.stride[k] = d->stride[k];
    }
}

/* The last I or P frame, if it hasn't been shown yet */
static int show_held(m12_dec *d)
{
    if (!d->holding)
        return 0;
    d->holding = 0;
    show(d, &d->held, &d->ref[1]);
    return 1;
}

/* Copy the macroblocks that no slice gave from the past reference frame (in
 * lines of the picture: of a field, or of the frame) */
static void fill_missing(m12_dec *d)
{
    int field = d->pic.structure != FRAME, bottom = d->pic.structure == BOTTOM;
    int a, count = d->mb_w * d->pic_mb_h;
    store *from = &d->ref[0];

    for (a = 0; a < count; a++) {
        lines l;
        static const int still[2] = { 0, 0 };
        if (d->done[a])
            continue;
        if (!from->ok) {
            store_black(d, from);
            from->ok = 1;
        }
        l.field = field;
        l.from = l.to = bottom;
        predict(d, from, l, a % d->mb_w, a / d->mb_w * 16, 16, still, 0);
    }
}

/* A first field whose second one didn't come: its lines are missing */
static void complete_pair(m12_dec *d)
{
    d->pic.structure = FRAME - d->field_wait;
    d->pic_mb_h = d->mb_h / 2;
    memset(d->done, 0, (size_t)d->mb_w * d->mb_h);
    if (!d->info.skipped)
        fill_missing(d);
    d->field_wait = 0;
}

/* The frame of B pictures is whole */
static int show_b(m12_dec *d)
{
    show(d, &d->info, d->info.skipped ? &d->ref[0] : &d->bframe);
    return 1;
}

/* Something other than a slice comes: the picture is done. 1: a frame to show */
static int finish_picture(m12_dec *d)
{
    d->pic_open = 0;
    if (!d->info.skipped)
        fill_missing(d);
    if (d->pic.structure != FRAME && !d->second) {
        d->field_wait = d->pic.structure;
        return 0;
    }
    d->field_wait = 0;
    if (d->info.type == M12_B)
        return show_b(d);
    d->held = d->info;
    return 0;
}

/* A first field alone, when nothing more can come for it. 1: a frame to show */
static int finish_pair(m12_dec *d)
{
    picture keep = d->pic;
    if (!d->field_wait)
        return 0;
    complete_pair(d);
    d->pic = keep;
    if (d->info.type == M12_B)
        return show_b(d);
    d->held = d->info;
    return 0;
}

/* How long a frame is shown, in fields (6.3.10, repeat_first_field) */
static int duration(const m12_dec *d, const picture *p)
{
    if (!p->repeat_first || p->structure != FRAME)
        return 2;
    if (d->progressive_seq)
        return p->top_first ? 6 : 4;
    return p->progressive ? 3 : 2;
}

/* The first slice, or whatever else, comes after a picture's headers.
 * Returns what m12_next() should, or 0. */
static int begin_picture(m12_dec *d)
{
    const picture *p = &d->pic;
    int b = p->type == M12_B;

    if (!d->seq_ok || !d->seq.decodable || p->type == 4) {  /* D.9.6 */
        d->pic_wait = 0;
        return 0;
    }
    d->second = d->field_wait && p->structure == FRAME - d->field_wait &&
                b == (d->info.type == M12_B);
    if (!d->second) {
        if (finish_pair(d))
            return M12_FRAME;
        if (!b) {
            store t;
            if (show_held(d))
                return M12_FRAME;
            t = d->ref[0];          /* the future frame is now the past */
            d->ref[0] = d->ref[1];
            d->ref[1] = t;
            d->ref[1].ok = 1;       /* it will be */
            d->holding = 1;
        }
        d->cur = b ? &d->bframe : &d->ref[1];
        memset(&d->info, 0, sizeof(d->info));
        d->info.type = p->type;
        d->info.fields = duration(d, p);
        d->info.interlaced = d->seq.mpeg2 && (p->structure != FRAME || !p->progressive);
        d->info.temporal_reference = p->tref;
        d->info.pts = p->pts;
    } else if (d->info.pts == M12_NO_PTS) {
        d->info.pts = p->pts;
    }
    /* References that aren't there: after a jump, or at the start. For the B
     * pictures after the first I picture, that is the nearest there is. */
    if (b && !d->ref[1].ok) {
        store_black(d, &d->ref[1]);
        d->ref[1].ok = 1;
    }
    if (p->type != M12_I && !d->ref[0].ok) {
        if (b)
            memcpy(d->ref[0].mem, d->ref[1].mem, store_size(d));
        else
            store_black(d, &d->ref[0]);
        d->ref[0].ok = 1;
    }
    d->pic_mb_h = p->structure == FRAME ? d->mb_h : d->mb_h / 2;
    memset(d->done, 0, (size_t)d->mb_w * d->mb_h);
    d->pic_wait = 0;
    d->pic_open = 1;
    return M12_PICTURE;
}

/* The same for a sequence header */
static int begin_sequence(m12_dec *d)
{
    /* a copy: next_seq keeps the extension's factors, as this may be called
     * twice for one header */
    m12_seq s = d->next_seq;
    int size;

    describe(d, &s);
    size = !d->seq_ok || s.coded_width != d->seq.coded_width ||
           s.coded_height != d->seq.coded_height || s.chroma != d->seq.chroma ||
           s.decodable != d->seq.decodable;
    if (size) {                     /* the last frames of the old size */
        if (finish_pair(d) || show_held(d))
            return M12_FRAME;
        d->seq_ok = 0;
        if (s.decodable) {
            uint8_t *t;
            d->mb_w = s.coded_width / 16;
            d->mb_h = s.coded_height / 16;
            d->chroma_h = s.chroma == 420 ? 8 : 16;
            d->stride[0] = s.coded_width;
            d->stride[1] = d->stride[2] = s.coded_width / 2;
            t = realloc(d->done, (size_t)d->mb_w * d->mb_h);
            if (!t)
                return M12_ERROR;
            d->done = t;
            if (store_alloc(d, &d->ref[0]) < 0 || store_alloc(d, &d->ref[1]) < 0 ||
                store_alloc(d, &d->bframe) < 0)
                return M12_ERROR;
        }
    }
    d->seq_wait = 0;
    if (d->seq_ok && !memcmp(&s, &d->seq, sizeof(s)))
        return 0;
    d->seq = s;
    d->seq_ok = 1;
    return M12_SEQUENCE;
}

int m12_next(m12_dec *d)
{
    for (;;) {
        bits b;
        int r, c;

        if (!d->have_unit) {
            r = next_unit(d);
            if (r != 1)
                return r;
            d->have_unit = 1;
        }
        c = d->code;
        bits_init(&b, d->buf + d->beg, d->unit_len);

        if (c == SC_EXTENSION) {
            extension(d, &b);
        } else if (c != SC_USER) {
            /* the headers before are complete; the unit stays for the next
             * call while there is something to return */
            if (d->seq_wait && (r = begin_sequence(d)) != 0)
                return r;
            if (d->pic_wait && (r = begin_picture(d)) != 0)
                return r;
            d->header = -1;
            if (c >= SC_SLICE_FIRST && c <= SC_SLICE_LAST) {
                if (d->pic_open && !d->info.skipped && d->pic.usable)
                    decode_slice(d, d->buf + d->beg, d->unit_len);
            } else {
                if (d->pic_open && finish_picture(d))
                    return M12_FRAME;
                if (c == SC_PICTURE) {
                    if (d->seq_ok)
                        picture_header(d, &b);
                } else if (c == SC_SEQUENCE) {
                    sequence_header(d, &b);
                } else if (c == SC_SEQUENCE_END || c == NO_CODE) {
                    if (d->seq_ok && (finish_pair(d) || show_held(d)))
                        return M12_FRAME;
                    if (c == NO_CODE)
                        return M12_END;
                }
            }
        }
        d->have_unit = 0;
    }
}

/* ======================================================================
 * the rest of the interface
 * ====================================================================== */

m12_dec *m12_create(void)
{
    m12_dec *d = calloc(1, sizeof(*d));
    if (!d)
        return NULL;
    /* a first buffer, so that there always is one */
    d->cap = 4096;
    d->buf = malloc((size_t)d->cap);
    if (!d->buf) {
        free(d);
        return NULL;
    }
    d->unit_len = -1;
    d->header = -1;
    d->out.pts = M12_NO_PTS;
    tables_init(d);
    return d;
}

void m12_destroy(m12_dec *d)
{
    if (!d)
        return;
    store_free(&d->ref[0]);
    store_free(&d->ref[1]);
    store_free(&d->bframe);
    free(d->done);
    free(d->buf);
    free(d);
}

const m12_seq *m12_sequence(const m12_dec *d)
{
    return &d->seq;
}

int m12_type(const m12_dec *d)
{
    return d->pic.type;
}

void m12_skip(m12_dec *d)
{
    if (d->pic_open && !d->second && d->info.type == M12_B)
        d->info.skipped = 1;
}

const m12_frame *m12_frame_get(const m12_dec *d)
{
    return &d->out;
}

void m12_reset(m12_dec *d, int keep_sequence)
{
    d->in_len = 0;
    d->flushing = 0;
    d->beg = d->end = d->scan = 0;
    d->unit_len = -1;
    d->state = 0;
    d->have_unit = 0;
    d->seq_wait = d->pic_wait = d->pic_open = d->field_wait = 0;
    d->holding = 0;
    d->header = -1;
    d->ref[0].ok = d->ref[1].ok = 0;
    if (!keep_sequence)
        d->seq_ok = 0;
    memcpy(d->matrix, d->seq_matrix, sizeof(d->matrix));
}

/* ======================================================================
 * RGB (6.3.6, Table 6-9)
 *
 * With Y = 219 E'Y + 16, Cb = 224 E'PB + 128, Cr = 224 E'PR + 128 and
 * E'Y = kr R + kg G + kb B, E'PB = (B - E'Y) / (2 - 2 kb), E'PR = (R - E'Y)
 * / (2 - 2 kr); solved for R, G and B.
 * ====================================================================== */

/* A pair of samples share a chrominance sample. PUT(q, R, G, B) stores one
 * and moves q on. LIGHT(v) is v >> 16, held to 0..255; most need no holding. */
#define LIGHT(to, v) do { \
        to = (v) >> 16; \
        if (to & ~255) \
            to = to < 0 ? 0 : 255; \
    } while (0)
#define PIXEL(PUT, l) do { \
        int R, G, B, light = luma[l]; \
        LIGHT(R, light + r); \
        LIGHT(G, light + g); \
        LIGHT(B, light + b); \
        PUT(q, R, G, B); \
    } while (0)
#define RGB_LINE(PUT) do { \
        for (x = 0; x < s->width; x += 2) { \
            int u = *pu++ - 128, v = *pv++ - 128; \
            int r = crv * v, g = -cgv * v - cgu * u, b = cbu * u; \
            PIXEL(PUT, py[x]); \
            if (x + 1 < s->width) \
                PIXEL(PUT, py[x + 1]); \
        } \
    } while (0)
#define PUT_BGRA(q, R, G, B) ((q)[0] = (uint8_t)(B), (q)[1] = (uint8_t)(G), \
                              (q)[2] = (uint8_t)(R), (q)[3] = 255, (q) += 4)
#define PUT_16(q, w) do { \
        uint16_t word = (uint16_t)(w); \
        memcpy(q, &word, 2); \
        (q) += 2; \
    } while (0)
#define PUT_565(q, R, G, B) PUT_16(q, (R) >> 3 << 11 | (G) >> 2 << 5 | (B) >> 3)
#define PUT_555(q, R, G, B) PUT_16(q, (R) >> 3 << 10 | (G) >> 3 << 5 | (B) >> 3)

void m12_to_rgb(const m12_dec *d, const m12_frame *f, uint8_t *dst,
                int stride, int format)
{
    const m12_seq *s = &d->seq;
    double kr = 0.299, kb = 0.114, kg;
    int cy, crv, cbu, cgv, cgu, x, y, matrix = s->matrix;
    int luma[256];

    if (!f->plane[0])
        return;
    if (matrix != 1 && matrix != 4 && matrix != 5 && matrix != 6 && matrix != 7)
        matrix = s->height < 600 ? 5 : 1;
    if (matrix == 1)
        kr = 0.2125, kb = 0.0721;
    else if (matrix == 4)
        kr = 0.30, kb = 0.11;
    else if (matrix == 7)
        kr = 0.212, kb = 0.087;
    kg = 1 - kr - kb;
    cy = (int)(255.0 / 219 * 65536 + 0.5);
    crv = (int)(255.0 / 224 * (2 - 2 * kr) * 65536 + 0.5);
    cbu = (int)(255.0 / 224 * (2 - 2 * kb) * 65536 + 0.5);
    cgv = (int)(255.0 / 224 * (2 - 2 * kr) * kr / kg * 65536 + 0.5);
    cgu = (int)(255.0 / 224 * (2 - 2 * kb) * kb / kg * 65536 + 0.5);

    for (x = 0; x < 256; x++)
        luma[x] = (x - 16) * cy + 32768;
    for (y = 0; y < s->height; y++, dst += stride) {
        /* 4:2:0: a line of chrominance serves two lines, of the same field
         * if the frame is interlaced (figures 6-2, 6-4) */
        int cl = s->chroma == 422 ? y : f->interlaced ? (y >> 2 << 1) + (y & 1) : y >> 1;
        const uint8_t *py = f->plane[0] + (size_t)y * f->stride[0];
        const uint8_t *pu = f->plane[1] + (size_t)cl * f->stride[1];
        const uint8_t *pv = f->plane[2] + (size_t)cl * f->stride[2];
        uint8_t *q = dst;

        if (format == M12_BGRA32)
            RGB_LINE(PUT_BGRA);
        else if (format == M12_RGB565)
            RGB_LINE(PUT_565);
        else
            RGB_LINE(PUT_555);
    }
}
