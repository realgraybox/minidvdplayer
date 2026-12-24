# Provenance of mpeg12dec.c and mpeg12dec.h

**Who wrote it.** All code in this repository was written by Claude (Anthropic;
model Claude Opus 5.6) in one session on 2026-12-23, at the request of
tinyvid's author, following his DECODER-BRIEF.md. No person wrote or edited
code in it.

**What can be claimed.** It was *written independently from the standard*. It
is not a "clean room" work: the model may have met other MPEG decoders in its
training, and can neither rule that out nor say which. In the session itself
no such source was opened, searched for or shown.

## Standard

ITU-T Rec. H.262 (02/2000) | ISO/IEC 13818-2:2000, the PDF the user attached.
ISO/IEC 11172-2 (MPEG-1) and IEEE 1180-1990 were **not** at hand; see below.

| Function or table in mpeg12dec.c | Clause |
|---|---|
| `find_prefix`, `next_unit` | 5.2.3, 6.2.1, Table 6-1 |
| `sequence_header`, `sequence_extension`, `display_extension`, `describe` | 6.2.2.1 to 6.2.2.4, 6.3.3 to 6.3.6, Tables 6-3 to 6-5; D.9.8, D.9.11, D.9.14 |
| `read_matrix`, `matrix_extension`, `default_intra` | 6.2.3.2, 6.3.11, 7.3.1 |
| `picture_header`, `picture_coding_extension` | 6.2.3, 6.2.3.1, 6.3.9, 6.3.10 |
| `extension` | 6.2.2.2, Table 6-2 |
| `code_addr`, `code_type`, `code_cbp`, `code_motion` | Tables B.1, B.2 to B.4, B.9, B.10; stuffing: D.9.2 |
| `code_dc_y`, `code_dc_c`, `code_both`, `code_zero`, `code_one` | Tables B.12 to B.15 |
| `scan_zigzag`, `scan_alternate`, `scale_nonlinear` | Figures 7-2, 7-3; Table 7-6 |
| `read_coefs` | 7.2.2, Table B.16, 7.3, 7.4.2 to 7.4.5; D.9.1, D.9.3 |
| `read_intra`, `reset_dc` | 7.2.1, 7.4.1, Tables 7-2, 7-4 |
| `idct`, `add_flat`, `flat` | 7.5, 7.6.8, annex A |
| `block`, `predict` | 7.6.3.7, 7.6.4, 7.6.7; edge: 7.6.3.8 |
| `read_vector`, `read_vectors`, `dual_vector` | 6.2.5.2, 7.6.3.1, 7.6.3.3, 7.6.3.4, 7.6.3.6, Table B.11 |
| `predict_mb`, `skipped` | 7.6.2, 7.6.3.5, 7.6.5, 7.6.6; full-pel: D.9.7 |
| `macroblock`, `decode_slice` | 6.1.3, 6.2.4, 6.2.5, 6.3.16, 6.3.17; D.9.5 |
| `begin_picture`, `finish_picture`, `finish_pair`, `duration` | 6.1.1.4, 6.1.1.11, 6.3.10, 7.1, 7.12 |
| `fill_missing` | the brief; compare D.12.1 |
| `m12_to_rgb` | 6.3.6, Table 6-9, figures 6-2 to 6-4 |

The large tables were not typed by hand: `tools/h262_tables.py` takes them from
the text of the PDF (`pdftotext -layout`) and also checks that the source has
exactly those values. `code_type` was typed from Tables B.2 to B.4.

## Where H.262 doesn't say enough about MPEG-1

Agreed with the user beforehand.

- **Mismatch control.** D.9.1 says one is added to or taken from an even
  coefficient. Which of the two was settled by trying: toward zero gives
  61 to 67 dB on three MPEG-1 streams of the kit, away from zero 37 to 48, none
  41 to 51. Before or after saturation makes no measurable difference.
- **Escape code.** D.9.3 gives lengths and ranges. The layout follows from
  them: 8 bits hold -127..127 and leave two values over, 0 and -128, to
  announce 8 more bits. Checked on a clip of ffmpeg's that uses both.
- **Pixel shapes.** H.262 doesn't have the 14 values. They were read off as what
  the *program* `ffprobe` reports for a file with each code in its header,
  rounded to 1/10000. No source was consulted.

The model knew these points in outline from its training; what the code rests on
is the text of D.9 and these measurements.

## Mathematics

- **Inverse DCT**: derived in the source from annex A's formula, by its
  separability and the symmetry of the cosine about the middle of the row. No
  published fast algorithm is used. The bounds that rule out overflow, and that
  of the short cut for blocks with F(0,0) alone, are worked out there too.
- **Means of four samples in a word**: from a + b = 2 (a | b) - (a ^ b), as
  shown there. It is a widely known identity.
- **RGB**: Table 6-9 solved for R, G and B.
- **IEEE 1180** limits in `tests/idcttest.c`: from general knowledge, with the
  user's consent, as the document wasn't at hand. The random numbers are not
  the document's.

## Files read

- DECODER-BRIEF.md, the PDF, the test kit
- tinyvid at `acc66df`, reduced checkout of the brief's section 2: `mpegplay.c`
  whole; `vlc.h` (not used); the beginning of `video/player.h`; from
  `video/player.c` `vid_set_aspect()`, `vid_set_size()` and some lines after
  them; the first lines of `LICENSE`; seven lines of the `Makefile`, found by a
  search for compiler options
- `mpegplay.c` calls libmpeg2 and liba52, so their function names and how they
  are called were seen. The interface here is the brief's.
- `xvid_trim.c` and `tests/xviddump.c` are in that checkout but were not opened.

No web page was opened and no web search made. The downloads were the tinyvid
checkout and Ubuntu's gcc-multilib package.

## Programs used

gcc 13.3, clang 18, valgrind, gcov, ffmpeg and ffprobe 6.1.1 (as programs, to
make clips and compare output), pdftotext, Python with numpy and Pillow, Xvfb.

## Rewritten because it felt remembered

Nothing was rewritten on that ground. A likeness the model isn't aware of is
possible; the comparison the brief plans is the check for that.

## Afterwards

Another session, which had read libmpeg2 and FFmpeg's decoders, put the
decoder into tinyvid. In `mpeg12dec.c` it changed two things. The loops of `m12_to_rgb` (a loop for each
pixel format, two samples at a time), for speed: the arithmetic is the same and
so is every pixel. And `sequence_header` passes over a header of fewer than its
8 bytes (6.2.2.1): MPEG-4 video uses the same start code for something shorter,
and was taken for MPEG-1. The rest is as delivered.

It compared `mpeg12dec.c` with both, function by function (runs of equal
tokens, names, and reading), and found nothing that had to be written again.
The longest equal run is in `idct`: the eight lines at its end that take sums
and differences of the even and odd parts, against FFmpeg's `simple_idct.c`.
The symmetry shown in the comment there gives them; the parts themselves are
calculated differently.
