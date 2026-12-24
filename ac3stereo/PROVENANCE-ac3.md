# Where ac3stereo.c is from

**Who wrote it.** Claude Opus 5.6, an AI model by Anthropic, on 2026-12-23, in
one session, at the request of tinyvid's author and following his brief
(`DECODER-BRIEF.md`, second version, part B). No person has reviewed the code
yet. The model may have met other AC-3 decoders in its training data; it can't
say which. In the session it opened no source of any other decoder or encoder.

The code was **written independently from the standard**: ATSC A/52:2018,
"Digital Audio Compression (AC-3, E-AC-3)", 25 January 2018, the PDF the user
attached. This is not a claim of a "clean room".

## Functions

| Function | Clauses |
|---|---|
| `get`, `skip` | 5.2 (order of bits); the bounds checks are our own |
| `ac3s_sync` | 5.3.1, 5.4.1, Tables 5.6 and 5.18, 5.4.2.1 and E2.1 (`bsid`) |
| `crc_ok`, `crc` table | 7.10.1; a byte at a time, derived from the polynomial |
| `read_bsi` | 5.3.2, 5.4.2, Table 5.8, D2.2 |
| `read_coupling_strategy` | 5.3.3, 5.4.3.7 to 5.4.3.13, 5.5, 7.1.3, 7.10.2 |
| `read_coordinates` | 5.3.3, 5.4.3.14 to 5.4.3.18, 7.4.3 |
| `read_exponents` | 7.1.2, 7.1.3 |
| `read_delta` | 5.4.3.47 to 5.4.3.57, 7.10.2 |
| `low_comp`, `allocate` | 7.2.2.1 to 7.2.2.7 |
| `read_mantissas` | 7.3.1 to 7.3.3, 7.3.5, Tables 7.18 to 7.23 |
| `noise`, `add_noise` | 7.3.4 |
| `decouple` | 7.4.1, 7.4.3, 7.3.4 |
| `read_block` | 5.3.3 (the order), 5.5, 7.2.2.1.1, 7.5.2, 7.5.4, 7.10.2 |
| `transform` | 7.9.4.1 and 7.9.4.2, steps 1 to 4 |
| `add_long`, `add_short` | 7.9.4.1 and 7.9.4.2, step 5 |
| `range_gain` | 7.7.1.2, Table 7.29 |
| `mix_levels` | 7.8.1, 7.8.2, Tables 5.8 to 5.10 |
| `put_block` | 7.8, 7.9.4.1 step 6 |
| `ac3s_decode` | 5.3, 7.10.1 |
| `ac3s_create` | twiddle factors 7.9.4.1 step 2, 7.9.4.2 step 2 |

The interface (`ac3stereo.h`) is the one in the brief.

## Tables

| Table | How |
|---|---|
| 5.18, 7.12, 7.14, 7.15, 7.16, 7.33 | from the text of the PDF by `tests/a52tables.py`. 7.14, 7.15, 7.16 and 7.33 were also looked at as page images |
| 5.18 | only the bit rates are stored; the sizes are calculated. All 38 rows agree |
| 7.12 | agrees with 7.13 in all 253 bins |
| 5.6, 5.8, 7.6 to 7.10, 7.18 | typed from the PDF |
| 7.11, 7.19 to 7.23, 7.29 | written as formulas |
| 5.9, 5.10 | 2^(-1/2), 2^(-3/4), 1/2 in place of 0.707, 0.595, 0.500 |

## Mathematics

- **Fourier transform:** derived here. The sum of 7.9.4.1 step 3 is split into
  even and odd terms until pairs are left. This is the well-known radix-2
  method: J. W. Cooley, J. W. Tukey, "An Algorithm for the Machine Calculation
  of Complex Fourier Series", Mathematics of Computation 19 (1965). No code
  was used.
- **Mixing before the transform:** transform, window and overlap are linear.
  Blocks with long and with short transforms are summed separately.
- **Random numbers:** x = 69069 x + 1 modulo 2^32, a multiplier due to
  G. Marsaglia. From general knowledge; no code was used.
- **Going back through the check word** (`tests/ac3smake.c`): derived from the
  polynomial.

## Where the standard is unclear, and what was chosen

- 7.2.2.4: the semicolon after the first `if` of `calc_lowcomp` is a misprint.
- 7.2.2.6: "deltnseg = 0" can't mean "off", since 0 stands for one segment. A
  separate flag is kept. Bands are counted from band 0 for coupling too.
- 7.2.1 doesn't name `cplleake` among the reasons to allocate bits anew. It is
  one: it changes the result.
- 7.2.2.1.1: only the offsets of channels in use count.
- 7.4.1 and 5.3.3: phase flags are for each band, not each sub-band.
- 7.8.2: a single surround channel is mixed at -3 dB (0.7071), not 0.7.
- 7.8.1: mono goes to both sides at full level, as the kit's WAV files have it.
- 7.10.2: conditions 2, 22, 25, 26, 27 and 28 aren't treated as errors. The
  frame can still be read, and the fields have a plain meaning.

## Files, pages and tools used

- The standard's PDF: clauses 4.3 to 8.2.4 except the encoder's overview,
  annexes C and D, the start of annex E.
- `tinyvid-ac3-kit.zip`, from the user.
- tinyvid at `acc66df`, by the reduced checkout of the brief's section 2. Read:
  parts of `mpegplay.c`, `tests/snr.py`, `tests/audio_sim.c` and lines of
  `tests/run.sh`. `third_party/` held only `minimp3.h`, `stb_image.h` and
  `xbmfont`. The history wasn't looked at.
- `mpegplay.c` calls the old AC-3 library, so the names of six of its functions
  and how they are called were seen. Its header and source were not.
- The `ffmpeg` and `ffprobe` programs, 6.1.1: test files, comparison, their
  help text and error messages. Not their source.
- gcc 13.3, clang 18, valgrind, gcov, Python with numpy, `pdftotext`.
- No web search, and no pages of the web.

## Rewritten

Nothing had to be written again under the brief's rule on remembered code.

## Afterwards

The decoder was put into tinyvid by another session, which had read liba52 and
FFmpeg's decoder. It changed the players (aviplay.c, mpegplay.c), the Makefile
and the tests, not ac3stereo.c or ac3stereo.h. It compared ac3stereo.c with
both, function by function (runs of equal tokens, names, and reading), and
found no function that had to be written again. `read_bsi` is the most alike:
it passes over the header fields in the order of the standard's table.
