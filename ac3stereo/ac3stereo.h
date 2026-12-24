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
 * ac3stereo.h: AC-3 (Dolby Digital) decoder, to 16-bit stereo.
 * Written independently from the standard, ATSC A/52:2018.
 */
#ifndef AC3STEREO_H
#define AC3STEREO_H

#include <stdint.h>

typedef struct ac3s_dec ac3s_dec;

#define AC3S_HEADER    7            /* bytes ac3s_sync() may read */
#define AC3S_MAX_FRAME 3840         /* bytes of the largest frame */
#define AC3S_SAMPLES   1536         /* stereo frames one frame gives */

/* Does an AC-3 frame begin at p? Its size in bytes, or 0 (also for Enhanced
 * AC-3). rate: samples a second; bitrate: bits a second; either may be NULL. */
int ac3s_sync(const uint8_t *p, int *rate, int *bitrate);

/* NULL: out of memory. Decoders share nothing: each may have its own thread. */
ac3s_dec *ac3s_create(void);
void ac3s_destroy(ac3s_dec *d);

/* Decode a whole frame of size bytes into pcm: AC3S_SAMPLES stereo frames,
 * mono on both sides, dual mono as left and right. Returns AC3S_SAMPLES (what
 * is damaged or cut off is silent, so the time line holds), or 0 if even the
 * headers can't be read: pcm is untouched then. */
int ac3s_decode(ac3s_dec *d, const uint8_t *frame, int size, int16_t *pcm);

/* After a jump: forget the frame before */
void ac3s_reset(ac3s_dec *d);

#endif
