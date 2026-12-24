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
 *
 * ac3stereo.c: AC-3 (Dolby Digital) decoder, to 16-bit stereo.
 *
 * Written independently from the standard, ATSC A/52:2018 "Digital Audio
 * Compression (AC-3, E-AC-3)"; numbers in the comments are its clauses and
 * tables. PROVENANCE-ac3.md tells where each part is from.
 *
 *   -DAC3S_NO_DITHER   coefficients without bits are zero (for tests)
 *   -DAC3S_NO_CRC      damaged frames are decoded too (for fuzzing)
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "ac3stereo.h"

#define BLOCKS 6                    /* audio blocks of a frame (5.1) */
#define BINS   256                  /* coefficients of a block */
#define BANDS  50                   /* bit allocation bands (7.2.1) */

/* ---- tables of the standard ------------------------------------------- */

/* Table 5.18, nominal bit rates in kbit/s. The sizes follow from them. */
static const uint16_t kbps_tab[19] = {
    32, 40, 48, 56, 64, 80, 96, 112, 128, 160,
    192, 224, 256, 320, 384, 448, 512, 576, 640
};
static const uint16_t rate_tab[3] = { 48000, 44100, 32000 };    /* 5.6 */

static const uint8_t slow_decay[4] = { 0x0f, 0x11, 0x13, 0x15 };        /* 7.6 */
static const uint8_t fast_decay[4] = { 0x3f, 0x53, 0x67, 0x7b };        /* 7.7 */
static const uint16_t slow_gain[4] = { 0x540, 0x4d8, 0x478, 0x410 };    /* 7.8 */
static const uint16_t db_knee[4] = { 0x000, 0x700, 0x900, 0xb00 };      /* 7.9 */
static const int16_t floor_tab[8] = {   /* 7.10; the last is 0xf800, signed */
    0x2f0, 0x2b0, 0x270, 0x230, 0x1f0, 0x170, 0x0f0, -2048
};

/* Table 7.12: the first bin of each band; one more for the end */
static const uint8_t band_start[51] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
    17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 31, 34, 37, 40, 43,
    46, 49, 55, 61, 67, 73, 79, 85, 97, 109, 121, 133, 157, 181, 205, 229, 253
};

/* Table 7.14 */
static const uint8_t log_add[256] = {
    64, 63, 62, 61, 60, 59, 58, 57, 56, 55, 54, 53, 52, 52, 51, 50,
    49, 48, 47, 47, 46, 45, 44, 44, 43, 42, 41, 41, 40, 39, 38, 38,
    37, 36, 36, 35, 35, 34, 33, 33, 32, 32, 31, 30, 30, 29, 29, 28,
    28, 27, 27, 26, 26, 25, 25, 24, 24, 23, 23, 22, 22, 21, 21, 21,
    20, 20, 19, 19, 19, 18, 18, 18, 17, 17, 17, 16, 16, 16, 15, 15,
    15, 14, 14, 14, 13, 13, 13, 13, 12, 12, 12, 12, 11, 11, 11, 11,
    10, 10, 10, 10, 10, 9, 9, 9, 9, 9, 8, 8, 8, 8, 8, 8,
    7, 7, 7, 7, 7, 7, 6, 6, 6, 6, 6, 6, 6, 6, 5, 5,
    5, 5, 5, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
    4, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

/* Table 7.15, in sixteenths */
static const uint8_t hearing[3][BANDS] = {
    { 0x4d, 0x4d, 0x44, 0x40, 0x3e, 0x3c, 0x3b, 0x3b, 0x3a, 0x3a, 0x3a, 0x3a, 0x3a,
      0x39, 0x39, 0x39, 0x38, 0x38, 0x37, 0x37, 0x36, 0x36, 0x35, 0x35, 0x34, 0x34,
      0x33, 0x32, 0x31, 0x30, 0x2f, 0x2f, 0x2f, 0x2f, 0x30, 0x31, 0x34, 0x39, 0x3e,
      0x42, 0x46, 0x49, 0x4a, 0x46, 0x44, 0x44, 0x52, 0x80, 0x84, 0x84 },
    { 0x4f, 0x4f, 0x46, 0x41, 0x3e, 0x3d, 0x3c, 0x3b, 0x3b, 0x3a, 0x3a, 0x3a, 0x3a,
      0x3a, 0x39, 0x39, 0x39, 0x38, 0x38, 0x38, 0x37, 0x37, 0x36, 0x36, 0x35, 0x35,
      0x34, 0x34, 0x32, 0x31, 0x30, 0x2f, 0x2f, 0x2f, 0x2f, 0x30, 0x32, 0x35, 0x39,
      0x3e, 0x42, 0x45, 0x4a, 0x49, 0x46, 0x44, 0x48, 0x63, 0x84, 0x84 },
    { 0x58, 0x58, 0x4b, 0x45, 0x42, 0x3f, 0x3e, 0x3d, 0x3c, 0x3b, 0x3b, 0x3b, 0x3a,
      0x3a, 0x3a, 0x3a, 0x3a, 0x3a, 0x3a, 0x3a, 0x39, 0x39, 0x39, 0x39, 0x38, 0x38,
      0x38, 0x37, 0x36, 0x35, 0x34, 0x33, 0x32, 0x31, 0x30, 0x2f, 0x2f, 0x2f, 0x30,
      0x31, 0x33, 0x35, 0x3c, 0x41, 0x47, 0x4a, 0x46, 0x44, 0x45, 0x4e }
};

/* Table 7.16 */
static const uint8_t bap_tab[64] = {
    0, 1, 1, 1, 1, 1, 2, 2, 3, 3, 3, 4, 4, 5, 5, 6,
    6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 9, 10,
    10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14,
    14, 14, 14, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15
};

/* Table 7.18: bits of the mantissas that aren't grouped */
static const uint8_t bap_bits[16] = {
    0, 0, 0, 3, 0, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16
};

/* Table 7.33: the first half; the second is its mirror image */
static const float window[256] = {
    0.00014f, 0.00024f, 0.00037f, 0.00051f, 0.00067f, 0.00086f, 0.00107f, 0.00130f,
    0.00157f, 0.00187f, 0.00220f, 0.00256f, 0.00297f, 0.00341f, 0.00390f, 0.00443f,
    0.00501f, 0.00564f, 0.00632f, 0.00706f, 0.00785f, 0.00871f, 0.00962f, 0.01061f,
    0.01166f, 0.01279f, 0.01399f, 0.01526f, 0.01662f, 0.01806f, 0.01959f, 0.02121f,
    0.02292f, 0.02472f, 0.02662f, 0.02863f, 0.03073f, 0.03294f, 0.03527f, 0.03770f,
    0.04025f, 0.04292f, 0.04571f, 0.04862f, 0.05165f, 0.05481f, 0.05810f, 0.06153f,
    0.06508f, 0.06878f, 0.07261f, 0.07658f, 0.08069f, 0.08495f, 0.08935f, 0.09389f,
    0.09859f, 0.10343f, 0.10842f, 0.11356f, 0.11885f, 0.12429f, 0.12988f, 0.13563f,
    0.14152f, 0.14757f, 0.15376f, 0.16011f, 0.16661f, 0.17325f, 0.18005f, 0.18699f,
    0.19407f, 0.20130f, 0.20867f, 0.21618f, 0.22382f, 0.23161f, 0.23952f, 0.24757f,
    0.25574f, 0.26404f, 0.27246f, 0.28100f, 0.28965f, 0.29841f, 0.30729f, 0.31626f,
    0.32533f, 0.33450f, 0.34376f, 0.35311f, 0.36253f, 0.37204f, 0.38161f, 0.39126f,
    0.40096f, 0.41072f, 0.42054f, 0.43040f, 0.44030f, 0.45023f, 0.46020f, 0.47019f,
    0.48020f, 0.49022f, 0.50025f, 0.51028f, 0.52031f, 0.53033f, 0.54033f, 0.55031f,
    0.56026f, 0.57019f, 0.58007f, 0.58991f, 0.59970f, 0.60944f, 0.61912f, 0.62873f,
    0.63827f, 0.64774f, 0.65713f, 0.66643f, 0.67564f, 0.68476f, 0.69377f, 0.70269f,
    0.71150f, 0.72019f, 0.72877f, 0.73723f, 0.74557f, 0.75378f, 0.76186f, 0.76981f,
    0.77762f, 0.78530f, 0.79283f, 0.80022f, 0.80747f, 0.81457f, 0.82151f, 0.82831f,
    0.83496f, 0.84145f, 0.84779f, 0.85398f, 0.86001f, 0.86588f, 0.87160f, 0.87716f,
    0.88257f, 0.88782f, 0.89291f, 0.89785f, 0.90264f, 0.90728f, 0.91176f, 0.91610f,
    0.92028f, 0.92432f, 0.92822f, 0.93197f, 0.93558f, 0.93906f, 0.94240f, 0.94560f,
    0.94867f, 0.95162f, 0.95444f, 0.95713f, 0.95971f, 0.96217f, 0.96451f, 0.96674f,
    0.96887f, 0.97089f, 0.97281f, 0.97463f, 0.97635f, 0.97799f, 0.97953f, 0.98099f,
    0.98236f, 0.98366f, 0.98488f, 0.98602f, 0.98710f, 0.98811f, 0.98905f, 0.98994f,
    0.99076f, 0.99153f, 0.99225f, 0.99291f, 0.99353f, 0.99411f, 0.99464f, 0.99513f,
    0.99558f, 0.99600f, 0.99639f, 0.99674f, 0.99706f, 0.99736f, 0.99763f, 0.99788f,
    0.99811f, 0.99831f, 0.99850f, 0.99867f, 0.99882f, 0.99895f, 0.99908f, 0.99919f,
    0.99929f, 0.99938f, 0.99946f, 0.99953f, 0.99959f, 0.99965f, 0.99969f, 0.99974f,
    0.99978f, 0.99981f, 0.99984f, 0.99986f, 0.99988f, 0.99990f, 0.99992f, 0.99993f,
    0.99994f, 0.99995f, 0.99996f, 0.99997f, 0.99998f, 0.99998f, 0.99998f, 0.99999f,
    0.99999f, 0.99999f, 0.99999f, 1.00000f, 1.00000f, 1.00000f, 1.00000f, 1.00000f,
    1.00000f, 1.00000f, 1.00000f, 1.00000f, 1.00000f, 1.00000f, 1.00000f, 1.00000f
};

/* ---- types ------------------------------------------------------------ */

typedef struct {
    const uint8_t *p;
    int pos, end;                   /* in bits */
    int bad;                        /* something was read beyond the end */
} bits_t;

/* One coded channel: full bandwidth, coupling or low frequency effects */
typedef struct {
    uint8_t exp[BINS], bap[BINS];
    int start, end;                 /* bins */
    int have_exp;                   /* exponents of this frame, for these bins */
    int coupled;                    /* they were sent for a coupled channel */
    int new_exp;                    /* sent in this block */
    int fine_snr, fast_gain;
    int delta;                      /* delta bit allocation is on */
    int nseg;
    uint8_t seg_off[8], seg_len[8], seg_ba[8];
} chan_t;

enum { CPL = 5, LFE = 6, CHANS = 7 };

/* What holds from block to block, but never beyond a frame (7.1.2) */
typedef struct {
    int fscod, acmod, lfe, nfch;
    int cmixlev, surmixlev;
    chan_t ch[CHANS];
    int gain_word[2];               /* dynrng, dynrng2 */
    /* coupling */
    int cplinu, begf, endf, phase_used, leak_ok;
    unsigned bandbits;              /* cplbndstrc, a bit for each sub-band */
    int nband;
    uint8_t incpl[5], coord_ok[5];
    uint8_t phase[18];
    float coord[5][18];
    uint8_t rematrix[4];
    /* bit allocation */
    int sdecay, fdecay, sgain, knee, floor;
    int coarse_snr, fast_leak, slow_leak;
} frame_t;

struct ac3s_dec {
    float delay[2][BINS];           /* second half of the block before */
    uint32_t noise;
    frame_t f;
    float coef[5][BINS], cpl[BINS];
    /* tables, computed by ac3s_create() */
    float down[25];                 /* 2 to the power of -n */
    float fft_cos[64], fft_sin[64];
    float tw_cos[2][128], tw_sin[2][128];   /* [0] long, [1] short transform */
    uint8_t rev[128];               /* 7-bit numbers, bits in reverse order */
    uint16_t crc[256];
};

/* ---- bits (5.2: most significant first) -------------------------------- */

/* 1 to 16 bits. Beyond the end: 0, and b->bad is set */
static unsigned get(bits_t *b, int n)
{
    int first = b->pos >> 3, last = (b->pos + n - 1) >> 3;
    uint32_t v;
    if (n > b->end - b->pos) {
        b->bad = 1;
        b->pos = b->end;
        return 0;
    }
    v = (uint32_t)b->p[first] << 16;
    if (last > first)
        v |= (uint32_t)b->p[first + 1] << 8;
    if (last > first + 1)
        v |= b->p[first + 2];
    v = (v >> (24 - (b->pos & 7) - n)) & ((1u << n) - 1);
    b->pos += n;
    return v;
}

static void skip(bits_t *b, int n)
{
    if (n > b->end - b->pos) {
        b->bad = 1;
        n = b->end - b->pos;
    }
    b->pos += n;
}

/* ---- frame level ------------------------------------------------------- */

int ac3s_sync(const uint8_t *p, int *rate, int *bitrate)
{
    int bsid = p[5] >> 3, fscod = p[4] >> 6, code = p[4] & 63, kbps, words;
    /* bsid first: where it is above 8, the other fields mean something else
     * (5.4.2.1, E2.1). Table 5.18 has no sizes for codes above 37. */
    if (p[0] != 0x0b || p[1] != 0x77 || bsid > 8 || fscod == 3 || code > 37)
        return 0;
    kbps = kbps_tab[code >> 1];
    /* Table 5.18: kbps * 1000 * 1536 / rate / 16; at 44.1 kHz that isn't
     * whole, and the lowest bit of the code says "one word more" */
    words = fscod == 0 ? kbps * 2 : fscod == 2 ? kbps * 3
          : kbps * 320 / 147 + (code & 1);
    if (rate)
        *rate = rate_tab[fscod];
    if (bitrate)
        *bitrate = kbps * 1000;
    return words * 2;
}

#ifndef AC3S_NO_CRC
/* 7.10.1: generator x^16 + x^15 + x^2 + 1; what is left is 0 if all is well */
static int crc_ok(const ac3s_dec *d, const uint8_t *p, int n)
{
    unsigned r = 0;
    while (n-- > 0)
        r = ((r << 8) & 0xffff) ^ d->crc[(r >> 8) ^ *p++];
    return r == 0;
}
#endif

/* 5.3.2, and D2.2, whose new fields are where the time codes were */
static int read_bsi(frame_t *f, bits_t *b)
{
    static const uint8_t channels[8] = { 2, 1, 2, 3, 3, 4, 4, 5 };  /* 5.8 */
    int i;
    skip(b, 5 + 3);                             /* bsid, bsmod */
    f->acmod = (int)get(b, 3);
    f->nfch = channels[f->acmod];
    if ((f->acmod & 1) && f->acmod != 1)
        f->cmixlev = (int)get(b, 2);
    if (f->acmod & 4)
        f->surmixlev = (int)get(b, 2);
    if (f->acmod == 2)
        skip(b, 2);                             /* dsurmod */
    f->lfe = (int)get(b, 1);
    for (i = 0; i < (f->acmod == 0 ? 2 : 1); i++) {
        skip(b, 5);                             /* dialnorm */
        if (get(b, 1))
            skip(b, 8);                         /* compr */
        if (get(b, 1))
            skip(b, 8);                         /* langcod */
        if (get(b, 1))
            skip(b, 5 + 2);                     /* mixlevel, roomtyp */
    }
    skip(b, 2);                                 /* copyrightb, origbs */
    /* timecod1e and timecod2e. Table 5.2 has each code after its own flag */
    if (get(b, 1))
        skip(b, 14);
    if (get(b, 1))
        skip(b, 14);
    if (get(b, 1))                              /* addbsi */
        skip(b, ((int)get(b, 6) + 1) * 8);
    return b->bad ? -1 : 0;
}

/* ---- side information of a block (5.3.3) ------------------------------- */

/* Coupling strategy. What was sent for another layout is no longer valid. */
static int read_coupling_strategy(frame_t *f, bits_t *b)
{
    int ch, i, n, begf, endf, was = f->cplinu;
    unsigned bandbits = 0;
    chan_t *c = &f->ch[CPL];

    f->cplinu = (int)get(b, 1);
    if (!f->cplinu) {
        memset(f->incpl, 0, sizeof(f->incpl));
        memset(f->coord_ok, 0, sizeof(f->coord_ok));
        c->have_exp = c->delta = f->leak_ok = 0;
        return 0;
    }
    for (ch = 0; ch < f->nfch; ch++) {
        f->incpl[ch] = (uint8_t)get(b, 1);
        if (!f->incpl[ch])
            f->coord_ok[ch] = 0;
    }
    if (f->acmod == 2) {
        f->phase_used = (int)get(b, 1);
        if (!f->phase_used)
            memset(f->phase, 0, sizeof(f->phase));
    }
    begf = (int)get(b, 4);
    endf = (int)get(b, 4);
    n = 3 + endf - begf;                        /* ncplsubnd, 5.4.3.12 */
    if (n < 1)
        return -1;
    f->nband = 1;
    for (i = 1; i < n; i++) {                   /* 5.4.3.13 */
        if (get(b, 1))
            bandbits |= 1u << i;
        else
            f->nband++;
    }
    if (!was || begf != f->begf || endf != f->endf) {
        c->have_exp = c->delta = 0;
        memset(f->coord_ok, 0, sizeof(f->coord_ok));
    }
    if (bandbits != f->bandbits)
        memset(f->coord_ok, 0, sizeof(f->coord_ok));
    f->begf = begf;
    f->endf = endf;
    f->bandbits = bandbits;
    c->start = 37 + 12 * begf;                  /* 7.1.3 */
    c->end = 37 + 12 * (endf + 3);
    return 0;
}

/* Coupling coordinates (7.4.3) and phase flags */
static int read_coordinates(const ac3s_dec *d, frame_t *f, bits_t *b)
{
    int ch, i, any = 0;
    for (ch = 0; ch < f->nfch; ch++) {
        int master;
        if (!f->incpl[ch])
            continue;
        if (!get(b, 1)) {                       /* cplcoe */
            if (!f->coord_ok[ch])
                return -1;
            continue;
        }
        any = f->coord_ok[ch] = 1;
        master = 3 * (int)get(b, 2);
        for (i = 0; i < f->nband; i++) {
            int e = (int)get(b, 4), m = (int)get(b, 4);
            /* the 8 is from the formula that applies them */
            f->coord[ch][i] = (e == 15 ? m * (8 / 16.0f) : (m + 16) * (8 / 32.0f))
                            * d->down[e + master];
        }
    }
    if (f->acmod == 2 && f->phase_used && any)
        for (i = 0; i < f->nband; i++)
            f->phase[i] = (uint8_t)get(b, 1);
    return 0;
}

/* 7.1.3. strategy: 1 D15, 2 D25, 3 D45. The coupling channel's first
 * exponent is only what the others start from. */
static int read_exponents(chan_t *c, bits_t *b, int strategy, int is_cpl)
{
    int size = 1 << (strategy - 1);             /* bins that share one */
    int left, i, k, e, bin = c->start;

    e = (int)get(b, 4);
    if (is_cpl) {
        e <<= 1;
        left = (c->end - c->start) / (3 * size);
    } else {
        c->exp[bin++] = (uint8_t)e;
        /* the three formulas of 7.1.3 in one */
        left = (c->end - 1 + 3 * (size - 1)) / (3 * size);
    }
    /* At most bin 252 is written: ends are 37 + a multiple of 3, up to 253 */
    while (left-- > 0) {
        int v = (int)get(b, 7), m[3];
        if (v > 124)
            return -1;
        m[0] = v / 25;
        m[1] = v / 5 % 5;
        m[2] = v % 5;
        for (i = 0; i < 3; i++) {
            e += m[i] - 2;
            if (e < 0 || e > 24)
                return -1;
            for (k = 0; k < size && bin < BINS; k++)
                c->exp[bin++] = (uint8_t)e;
        }
    }
    c->have_exp = c->new_exp = 1;
    return 0;
}

/* Delta bit allocation, one channel's segments (5.4.3.50 to 5.4.3.57) */
static int read_delta(chan_t *c, bits_t *b)
{
    int i, band = 0;
    c->nseg = (int)get(b, 3) + 1;
    for (i = 0; i < c->nseg; i++) {
        c->seg_off[i] = (uint8_t)get(b, 5);
        c->seg_len[i] = (uint8_t)get(b, 4);
        c->seg_ba[i] = (uint8_t)get(b, 3);
        band += c->seg_off[i] + c->seg_len[i];
    }
    c->delta = 1;
    return band > BANDS ? -1 : 0;               /* 7.10.2, 15 and 16 */
}

/* ---- bit allocation (7.2.2) -------------------------------------------- */

/* calc_lowcomp() of 7.2.2.4. (The semicolon after its first "if" is taken for
 * a misprint: with it, the value would be 384 for every band below 7.) */
static int low_comp(int a, int here, int next, int band)
{
    if (band >= 20)
        a -= 128;
    else if (here + 256 == next)
        a = band < 7 ? 384 : 320;
    else if (here > next)
        a -= 64;
    return a < 0 ? 0 : a;
}

static void allocate(const frame_t *f, chan_t *c, int which)
{
    int power[BANDS + 1], mask[BANDS];
    int first, last, band, bin, i, k;
    int fgain = (c->fast_gain + 1) << 7;                        /* 7.11 */
    int snr = (((f->coarse_snr - 15) * 16) + c->fine_snr) * 4;  /* 7.2.2.1 */
    int low = 0, fast = f->fast_leak, slow = f->slow_leak;
    int settled = which == CPL;     /* the leaks run on from band to band */

    for (first = 0; band_start[first + 1] <= c->start; first++)
        ;
    /* 7.2.2.2 and 7.2.2.3: power of each bin, added up over each band */
    bin = c->start;
    for (band = first; bin < c->end; band++) {
        int end = band_start[band + 1] < c->end ? band_start[band + 1] : c->end;
        int sum = 3072 - c->exp[bin] * 128;
        while (++bin < end) {
            int x = 3072 - c->exp[bin] * 128, diff = sum - x;
            int far = (diff < 0 ? -diff : diff) >> 1;
            sum = (diff < 0 ? x : sum) + log_add[far > 255 ? 255 : far];
        }
        power[band] = sum;
    }
    last = band;
    power[last] = 0;                /* never looked at, but defined */

    /* 7.2.2.4 and 7.2.2.5: excitation, then the masking curve */
    for (band = first; band < last; band++) {
        int p = power[band], e, h;
        /* the lfe channel ends with band 6, which has no band after it */
        if (which != CPL && band < 22 && !(last == 7 && band == 6))
            low = low_comp(low, p, power[band + 1], band);
        if (band >= 22)
            low = 0;
        if (!settled) {
            fast = p - fgain;
            slow = p - f->sgain;
            e = fast - low;
            settled = band == 6 || (band >= 2 && p <= power[band + 1]);
        } else {
            fast -= f->fdecay;
            if (fast < p - fgain)
                fast = p - fgain;
            slow -= f->sdecay;
            if (slow < p - f->sgain)
                slow = p - f->sgain;
            e = fast - low > slow ? fast - low : slow;
        }
        if (p < f->knee)
            e += (f->knee - p) >> 2;
        h = hearing[f->fscod][band] * 16;
        mask[band] = e > h ? e : h;
    }

    /* 7.2.2.6. Bands are counted from 0, for the coupling channel too */
    if (c->delta) {
        band = 0;
        for (i = 0; i < c->nseg; i++) {
            int ba = c->seg_ba[i];
            band += c->seg_off[i];
            for (k = 0; k < c->seg_len[i]; k++, band++)
                if (band >= first && band < last)
                    mask[band] += (ba >= 4 ? ba - 3 : ba - 4) * 128;
        }
    }

    /* 7.2.2.7 */
    bin = c->start;
    for (band = first; band < last; band++) {
        int end = band_start[band + 1] < c->end ? band_start[band + 1] : c->end;
        int m = mask[band] - snr - f->floor;
        m = (m < 0 ? 0 : m & 0x1fe0) + f->floor;
        for (; bin < end; bin++) {
            int x = 3072 - c->exp[bin] * 128 - m;
            x = x < 0 ? 0 : x >> 5;
            c->bap[bin] = bap_tab[x > 63 ? 63 : x];
        }
    }
}

/* ---- mantissas (7.3) --------------------------------------------------- */

typedef struct {                    /* groups that aren't used up (7.3.5) */
    float v3[2], v5[2], v11;
    int n3, n5, n11;
} groups_t;

/* One channel's coefficients into out[start..end-1]; 0 where the bap is 0.
 * Codes that the tables 7.19 to 7.23 don't have are errors (7.10.2). */
static int read_mantissas(const ac3s_dec *d, const chan_t *c, bits_t *b,
                          groups_t *g, float *out)
{
    int bin, v;
    float x;
    for (bin = c->start; bin < c->end; bin++) {
        int bap = c->bap[bin];
        switch (bap) {
        case 0:
            x = 0;
            break;
        case 1:
            if (!g->n3) {
                v = (int)get(b, 5);
                if (v > 26)
                    return -1;
                x = (v / 9 - 1) * (2 / 3.0f);
                g->v3[1] = (v / 3 % 3 - 1) * (2 / 3.0f);
                g->v3[0] = (v % 3 - 1) * (2 / 3.0f);
                g->n3 = 2;
            } else
                x = g->v3[--g->n3];
            break;
        case 2:
            if (!g->n5) {
                v = (int)get(b, 7);
                if (v > 124)
                    return -1;
                x = (v / 25 - 2) * (2 / 5.0f);
                g->v5[1] = (v / 5 % 5 - 2) * (2 / 5.0f);
                g->v5[0] = (v % 5 - 2) * (2 / 5.0f);
                g->n5 = 2;
            } else
                x = g->v5[--g->n5];
            break;
        case 4:
            if (!g->n11) {
                v = (int)get(b, 7);
                if (v > 120)
                    return -1;
                x = (v / 11 - 5) * (2 / 11.0f);
                g->v11 = (v % 11 - 5) * (2 / 11.0f);
                g->n11 = 1;
            } else {
                x = g->v11;
                g->n11 = 0;
            }
            break;
        case 3:
            v = (int)get(b, 3);
            if (v > 6)
                return -1;
            x = (v - 3) * (2 / 7.0f);
            break;
        case 5:
            v = (int)get(b, 4);
            if (v > 14)
                return -1;
            x = (v - 7) * (2 / 15.0f);
            break;
        default: {                              /* 7.3.2: two's complement */
            int n = bap_bits[bap];
            v = (int)get(b, n);
            if (v >> (n - 1))
                v -= 1 << n;
            x = v * d->down[n - 1];
        } }
        out[bin] = x * d->down[c->exp[bin]];
    }
    return b->bad ? -1 : 0;
}

/* 7.3.4: evenly spread between -0.707 and 0.707. The numbers come from a
 * congruential generator, x = 69069 x + 1 (Marsaglia), its upper 16 bits. */
static float noise(ac3s_dec *d)
{
#ifdef AC3S_NO_DITHER
    (void)d;
    return 0;
#else
    d->noise = d->noise * 69069u + 1u;
    return ((int)(d->noise >> 16) - 32768) * (0.707f / 32768);
#endif
}

/* The channel's own bins without bits get noise, if the stream wants it */
static void add_noise(ac3s_dec *d, const chan_t *c, float *x)
{
    int bin;
    for (bin = c->start; bin < c->end; bin++)
        if (!c->bap[bin])
            x[bin] = noise(d) * d->down[c->exp[bin]];
}

/* 7.4: a channel's upper bins, from the coupling channel. Noise is made for
 * each channel anew (7.3.4). */
static void decouple(ac3s_dec *d, const frame_t *f, int ch, int dither)
{
    const chan_t *c = &f->ch[CPL];
    int bin = c->start, sub, band = -1;
    for (sub = 0; bin < c->end; sub++) {
        int end = bin + 12;
        float g;
        if (!(f->bandbits >> sub & 1))
            band++;
        g = f->coord[ch][band];
        if (ch == 1 && f->phase[band])          /* only ever set in 2/0 */
            g = -g;
        for (; bin < end; bin++)
            d->coef[ch][bin] = g * (dither && !c->bap[bin]
                             ? noise(d) * d->down[c->exp[bin]] : d->cpl[bin]);
    }
}

/* ---- a block: everything up to the coefficients ------------------------ */

/* Fills d->coef (whole rows) and short_block. -1: damaged */
static int read_block(ac3s_dec *d, bits_t *b, int blk, uint8_t *short_block)
{
    frame_t *f = &d->f;
    uint8_t dither[5];
    int strategy[CHANS];
    int ch, i, n, again = 0, silent, cpl_read = 0;
    groups_t g;

    for (ch = 0; ch < f->nfch; ch++)
        short_block[ch] = (uint8_t)get(b, 1);
    for (ch = 0; ch < f->nfch; ch++)
        dither[ch] = (uint8_t)get(b, 1);
    for (i = 0; i < (f->acmod == 0 ? 2 : 1); i++)
        if (get(b, 1))
            f->gain_word[i] = (int)get(b, 8);

    /* coupling */
    if (get(b, 1)) {
        if (read_coupling_strategy(f, b) < 0)
            return -1;
        again = 1;
    } else if (blk == 0)
        return -1;
    if (f->cplinu && read_coordinates(d, f, b) < 0)
        return -1;

    /* rematrixing; Table 5.15 */
    if (f->acmod == 2) {
        if (get(b, 1)) {
            n = !f->cplinu || f->begf > 2 ? 4 : f->begf > 0 ? 3 : 2;
            for (i = 0; i < n; i++)
                f->rematrix[i] = (uint8_t)get(b, 1);
        } else if (blk == 0)
            return -1;
    }

    /* exponent strategies and bandwidths */
    memset(strategy, 0, sizeof(strategy));
    if (f->cplinu)
        strategy[CPL] = (int)get(b, 2);
    for (ch = 0; ch < f->nfch; ch++)
        strategy[ch] = (int)get(b, 2);
    if (f->lfe)
        strategy[LFE] = (int)get(b, 1);
    for (ch = 0; ch < f->nfch; ch++) {
        chan_t *c = &f->ch[ch];
        if (strategy[ch]) {
            c->coupled = f->incpl[ch];
            c->end = f->ch[CPL].start;
            if (!c->coupled) {
                n = (int)get(b, 6);             /* chbwcod */
                if (n > 60)
                    return -1;
                c->end = (n + 12) * 3 + 37;
            }
        } else if (!c->have_exp || c->coupled != f->incpl[ch]
                   || (c->coupled && c->end != f->ch[CPL].start))
            return -1;                          /* old ones don't fit (5.5) */
    }
    f->ch[LFE].end = 7;

    /* exponents: the coupling channel, the others, lfe */
    for (i = 0; i < CHANS; i++) {
        chan_t *c;
        ch = i == 0 ? CPL : i == CHANS - 1 ? LFE : i - 1;
        c = &f->ch[ch];
        c->new_exp = 0;
        if (strategy[ch]) {
            if (read_exponents(c, b, strategy[ch], ch == CPL) < 0)
                return -1;
            if (ch < CPL)
                skip(b, 2);                     /* gainrng: 7.9.5 */
        } else if (!c->have_exp && (ch == CPL ? f->cplinu : ch == LFE && f->lfe))
            return -1;
    }

    /* bit allocation parameters */
    if (get(b, 1)) {
        f->sdecay = slow_decay[get(b, 2)];
        f->fdecay = fast_decay[get(b, 2)];
        f->sgain = slow_gain[get(b, 2)];
        f->knee = db_knee[get(b, 2)];
        f->floor = floor_tab[get(b, 3)];
        again = 1;
    } else if (blk == 0)
        return -1;
    if (get(b, 1)) {
        f->coarse_snr = (int)get(b, 6);
        for (i = 0; i < CHANS; i++) {
            ch = i == 0 ? CPL : i == CHANS - 1 ? LFE : i - 1;
            if (ch == CPL ? f->cplinu : ch == LFE ? f->lfe : ch < f->nfch) {
                f->ch[ch].fine_snr = (int)get(b, 4);
                f->ch[ch].fast_gain = (int)get(b, 3);
            }
        }
        again = 1;
    } else if (blk == 0)
        return -1;
    if (f->cplinu) {
        if (get(b, 1)) {
            f->fast_leak = ((int)get(b, 3) << 8) + 768;
            f->slow_leak = ((int)get(b, 3) << 8) + 768;
            f->leak_ok = 1;
            again = 1;
        } else if (!f->leak_ok)
            return -1;
    }

    /* delta bit allocation: 0 as before, 1 new, 2 none, 3 reserved */
    if (get(b, 1)) {
        int how[6];
        for (i = 0; i < 6; i++) {
            how[i] = 0;
            if (i == 0 ? f->cplinu : i <= f->nfch)
                how[i] = (int)get(b, 2);
        }
        for (i = 0; i < 6; i++) {
            chan_t *c = &f->ch[i == 0 ? CPL : i - 1];
            if (how[i] == 3 || (how[i] == 1 && read_delta(c, b) < 0))
                return -1;
            if (how[i] == 2)
                c->delta = 0;
        }
        again = 1;
    }
    if (get(b, 1))
        skip(b, (int)get(b, 9) * 8);
    if (b->bad)
        return -1;

    /* 7.2.2.1.1: no bits at all if every offset in use is 0 */
    silent = f->coarse_snr == 0;
    for (ch = 0; ch < CHANS; ch++)
        if (ch == CPL ? f->cplinu : ch == LFE ? f->lfe : ch < f->nfch)
            silent = silent && f->ch[ch].fine_snr == 0;
    for (ch = 0; ch < CHANS; ch++)
        if ((ch == CPL ? f->cplinu : ch == LFE ? f->lfe : ch < f->nfch)
            && (again || f->ch[ch].new_exp)) {
            if (silent)
                memset(f->ch[ch].bap, 0, BINS);
            else
                allocate(f, &f->ch[ch], ch);
        }

    /* mantissas; those of the coupling channel follow the first channel
     * that uses them */
    memset(&g, 0, sizeof(g));
    memset(d->coef, 0, sizeof(d->coef));
    for (ch = 0; ch < f->nfch; ch++) {
        if (read_mantissas(d, &f->ch[ch], b, &g, d->coef[ch]) < 0)
            return -1;
        if (dither[ch])
            add_noise(d, &f->ch[ch], d->coef[ch]);
        if (f->incpl[ch]) {
            if (!cpl_read && read_mantissas(d, &f->ch[CPL], b, &g, d->cpl) < 0)
                return -1;
            cpl_read = 1;
            decouple(d, f, ch, dither[ch]);
        }
    }
    if (f->lfe) {                               /* not used, but in the way */
        float lost[BINS];
        if (read_mantissas(d, &f->ch[LFE], b, &g, lost) < 0)
            return -1;
    }

    /* 7.5: up to the lower of the two ends. In a coupled channel that is
     * where coupling begins, as in the tables 7.26 to 7.28. */
    if (f->acmod == 2) {
        static const uint8_t edge[5] = { 13, 25, 37, 61, 253 };
        n = f->ch[0].end < f->ch[1].end ? f->ch[0].end : f->ch[1].end;
        for (i = 0; i < 4; i++) {
            int bin;
            for (bin = edge[i]; f->rematrix[i] && bin < edge[i + 1] && bin < n; bin++) {
                float l = d->coef[0][bin], r = d->coef[1][bin];
                d->coef[0][bin] = l + r;
                d->coef[1][bin] = l - r;
            }
        }
    }
    return 0;
}

/* ---- transform (7.9.4) -------------------------------------------------- */

/* Steps 2 to 4 for n = 128 (long) or 64 (short) points. The coefficients are
 * x[0], x[step], ... The Fourier transform in the middle is the sum of step 3
 * split into even and odd terms again and again, from pairs up. */
static void transform(const ac3s_dec *d, const float *x, int step,
                      float *re, float *im)
{
    int n = 128 / step, k, half, i;
    const float *tc = d->tw_cos[step - 1], *ts = d->tw_sin[step - 1];

    for (k = 0; k < n; k++) {
        float a = x[step * (2 * n - 1 - 2 * k)], b = x[step * 2 * k];
        i = d->rev[k * step];
        re[i] = a * tc[k] - b * ts[k];
        im[i] = b * tc[k] + a * ts[k];
    }
    for (half = 1; half < n; half *= 2) {
        for (k = 0; k < half; k++) {
            float c = d->fft_cos[k * (64 / half)], s = d->fft_sin[k * (64 / half)];
            for (i = k; i < n; i += 2 * half) {
                int j = i + half;
                float br = re[j] * c - im[j] * s, bi = im[j] * c + re[j] * s;
                re[j] = re[i] - br;
                im[j] = im[i] - bi;
                re[i] += br;
                im[i] += bi;
            }
        }
    }
    for (k = 0; k < n; k++) {
        float a = re[k], b = im[k];
        re[k] = a * tc[k] - b * ts[k];
        im[k] = b * tc[k] + a * ts[k];
    }
}

/* Step 5: the windowed block is added to now[] (first half) and next[] */
static void add_long(const ac3s_dec *d, const float *x, float *now, float *next)
{
    float re[128], im[128];
    const float *w = window;
    int n;
    transform(d, x, 1, re, im);
    for (n = 0; n < 64; n++) {
        now[2 * n] -= im[64 + n] * w[2 * n];
        now[2 * n + 1] += re[63 - n] * w[2 * n + 1];
        now[128 + 2 * n] -= re[n] * w[128 + 2 * n];
        now[129 + 2 * n] += im[127 - n] * w[129 + 2 * n];
        next[2 * n] -= re[64 + n] * w[255 - 2 * n];
        next[2 * n + 1] += im[63 - n] * w[254 - 2 * n];
        next[128 + 2 * n] += im[n] * w[127 - 2 * n];
        next[129 + 2 * n] -= re[127 - n] * w[126 - 2 * n];
    }
}

static void add_short(const ac3s_dec *d, const float *x, float *now, float *next)
{
    float re[64], im[64];
    const float *w = window;
    int n;
    transform(d, x, 2, re, im);                 /* even coefficients */
    for (n = 0; n < 64; n++) {
        now[2 * n] -= im[n] * w[2 * n];
        now[2 * n + 1] += re[63 - n] * w[2 * n + 1];
        now[128 + 2 * n] -= re[n] * w[128 + 2 * n];
        now[129 + 2 * n] += im[63 - n] * w[129 + 2 * n];
    }
    transform(d, x + 1, 2, re, im);             /* odd coefficients */
    for (n = 0; n < 64; n++) {
        next[2 * n] -= re[n] * w[255 - 2 * n];
        next[2 * n + 1] += im[63 - n] * w[254 - 2 * n];
        next[128 + 2 * n] += im[n] * w[127 - 2 * n];
        next[129 + 2 * n] -= re[63 - n] * w[126 - 2 * n];
    }
}

/* ---- mixing and output ------------------------------------------------- */

/* 7.7.1.2: X is -4 to 3 and counts doublings, less one; 0.1Y is the rest */
static float range_gain(int word)
{
    int x = word >> 5, y = word & 31;
    if (x > 3)
        x -= 8;
    return (32 + y) * (1 << (x + 4)) * (1 / 512.0f);
}

/* 7.8: Lo/Ro. How much of each channel goes left and right, scaled so that
 * the sum for one side is 1 (7.8.1) */
static void mix_levels(const frame_t *f, float side[2][5])
{
    /* Tables 5.9 and 5.10, exact; the reserved code takes the middle value */
    static const float clev[4] = { 0.70710678f, 0.59460356f, 0.5f, 0.59460356f };
    static const float slev[4] = { 0.70710678f, 0.5f, 0, 0.5f };
    float c = 0, s = 0, norm;
    int ch = 0;

    memset(side, 0, 2 * 5 * sizeof(float));
    if (f->acmod == 1) {                        /* mono: both sides */
        side[0][0] = side[1][0] = 1;
        return;
    }
    if (f->acmod & 1)
        c = clev[f->cmixlev];
    if (f->acmod & 4)
        s = slev[f->surmixlev] * (f->acmod & 2 ? 1 : 0.70710678f);
    norm = 1 / (1 + c + s);
    /* the order of channels: Table 5.8 */
    side[0][ch++] = norm;
    if (f->acmod & 1) {
        side[0][ch] = side[1][ch] = c * norm;
        ch++;
    }
    side[1][ch++] = norm;
    if (f->acmod & 4) {
        side[0][ch] = s * norm;
        if (f->acmod & 2)
            ch++;
        side[1][ch] = s * norm;
    }
}

/* The block in d->coef to sound. Channels with the same transform are mixed
 * before it: that is a sum either way. Long and short ones are kept apart. */
static void put_block(ac3s_dec *d, float side[2][5], const uint8_t *short_block,
                      int good, int16_t *pcm)
{
    const frame_t *f = &d->f;
    int lr, ch, kind, i;

    for (lr = 0; lr < 2; lr++) {
        float now[BINS], next[BINS], mix[BINS];
        if (lr == 1 && good && f->acmod == 1) {
            memcpy(d->delay[1], d->delay[0], sizeof(d->delay[1]));
            for (i = 0; i < BINS; i++)
                pcm[2 * i + 1] = pcm[2 * i];
            break;
        }
        memcpy(now, d->delay[lr], sizeof(now));
        memset(next, 0, sizeof(next));
        for (kind = 0; good && kind < 2; kind++) {
            int any = 0;
            for (ch = 0; ch < f->nfch; ch++) {
                float g = side[lr][ch];
                if (short_block[ch] != kind || g == 0)
                    continue;
                g *= range_gain(f->gain_word[f->acmod == 0 ? ch : 0]);
                if (!any)
                    memset(mix, 0, sizeof(mix));
                any = 1;
                for (i = 0; i < BINS; i++)
                    mix[i] += g * d->coef[ch][i];
            }
            if (any)
                (kind ? add_short : add_long)(d, mix, now, next);
        }
        memcpy(d->delay[lr], next, sizeof(next));
        /* step 6, to the nearest of 16 bits, limited */
        for (i = 0; i < BINS; i++) {
            float v = now[i] * (2 * 32767.0f);
            pcm[2 * i + lr] = v >= 32767 ? 32767 : v <= -32768 ? -32768
                            : (int16_t)((int)(v + 32768.5f) - 32768);
        }
    }
}

int ac3s_decode(ac3s_dec *d, const uint8_t *frame, int size, int16_t *pcm)
{
    frame_t *f = &d->f;
    float side[2][5];
    uint8_t short_block[5];
    bits_t b;
    int whole, limit, good, blk;

    if (size < AC3S_HEADER || (whole = ac3s_sync(frame, NULL, NULL)) == 0)
        return 0;
    if (size > whole)
        size = whole;
    memset(f, 0, sizeof(*f));
    f->fscod = frame[4] >> 6;
    b.p = frame;
    b.pos = 5 * 8;                              /* after syncinfo */
    b.bad = 0;
    /* a whole frame ends with auxdatae, crcrsv and crc2 (5.3.4, 5.3.5) */
    b.end = size < whole ? size * 8 : whole * 8 - 18;
    if (read_bsi(f, &b) < 0)
        return 0;
    mix_levels(f, side);

    limit = BLOCKS;
#ifndef AC3S_NO_CRC
    {
        /* 7.10.1: crc1 is for the first 5/8, which hold blocks 0 and 1; the
         * sync word isn't covered. A check that needs bytes that were cut off
         * can't be made. */
        int part = ((whole >> 2) + (whole >> 4)) * 2;
        if (size >= part && !crc_ok(d, frame + 2, part - 2))
            limit = 0;
        else if (size == whole && !crc_ok(d, frame + 2, whole - 2))
            limit = 2;
    }
#endif
    /* After an error nobody knows where the next block begins: the rest of
     * the frame is silent (what was heard before still fades out). */
    good = 1;
    for (blk = 0; blk < BLOCKS; blk++) {
        good = good && blk < limit && read_block(d, &b, blk, short_block) == 0;
        put_block(d, side, short_block, good, pcm + blk * 2 * BINS);
    }
    return AC3S_SAMPLES;
}

/* ---- life and death ----------------------------------------------------- */

ac3s_dec *ac3s_create(void)
{
    const double pi = 3.14159265358979323846;
    ac3s_dec *d = calloc(1, sizeof(*d));
    int i, k;
    if (!d)
        return NULL;
    d->noise = 1;
    for (i = 0; i < 25; i++)
        d->down[i] = 1.0f / (float)(1L << i);
    /* Sines as shifted cosines: gcc would join cos(x) and sin(x) into
     * sincos(), which an old libm doesn't have. */
    for (i = 0; i < 64; i++) {
        d->fft_cos[i] = (float)cos(2 * pi * i / 128);
        d->fft_sin[i] = (float)cos(2 * pi * i / 128 - pi / 2);
    }
    for (k = 0; k < 2; k++)                     /* xcos1, xsin1; xcos2, xsin2 */
        for (i = 0; i < 128 >> k; i++) {
            double a = 2 * pi * (8 * i + 1) / (4096 >> k);
            d->tw_cos[k][i] = (float)-cos(a);
            d->tw_sin[k][i] = (float)-cos(a - pi / 2);
        }
    for (i = 0; i < 128; i++)
        for (k = 0; k < 7; k++)
            if (i >> k & 1)
                d->rev[i] |= (uint8_t)(64 >> k);
    for (i = 0; i < 256; i++) {
        unsigned r = (unsigned)i << 8;
        for (k = 0; k < 8; k++)
            r = (r << 1) ^ (r & 0x8000 ? 0x18005 : 0);
        d->crc[i] = (uint16_t)r;
    }
    return d;
}

void ac3s_destroy(ac3s_dec *d)
{
    free(d);
}

void ac3s_reset(ac3s_dec *d)
{
    memset(d->delay, 0, sizeof(d->delay));
}
