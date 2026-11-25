# ATRAC9 decoding specification (clean-room, Team A)

Status: functional specification for implementing an ATRAC9 decoder (libSceAjm codec 1)
without reading any existing decoder source. It is written in prose and numeric tables only.
Team B implements from this document alone.

**Provenance (for audit only; implementers must not consult these):**

- Primary: LibAtrac9 by Alex Barney, MIT licence, `github.com/Thealexbarney/LibAtrac9`,
  commit `efca2e3af35562a09a9bb6deed90e45b4b824dc4` (2025-03-14). Both its C and C# variants
  were read.
- Cross-check: FFmpeg `libavcodec/atrac9dec.c` and `atrac9tab.h`, LGPL-2.1-or-later,
  last commit touching the decoder `f16c3cc5aa99192920e2dfe2f9604097b5375ce7`.
- Each of the 52 Huffman codebooks in Appendix B was checked mechanically: the LibAtrac9
  tables and the FFmpeg tables (stored in a different form) give identical code sets. Every
  codebook is a complete prefix code. The band-extension tables also agree exactly between
  the two sources.
- Where the two sources disagree, this document follows LibAtrac9. The exceptions are
  15.1, 15.3 and 15.6, where LibAtrac9's behaviour is undefined (it reads or writes out of
  bounds). Section 15 records every disagreement.
- Checked by running code (in a scratch folder outside the repo): the 12.5 transform, as
  written here, matched the reference bit for bit on 89,600 samples (N = 64/128/256). The
  12.4 noise generator matched on 9,363 seeds.

---

## 0. Conventions

- **Bit order.** All bitstream data, including the 4-byte config, is read most significant
  bit first. Byte 0 bit 7 is the first bit. A field of width *w* is the next *w* bits read as
  an unsigned big-endian integer.
- **Signed fixed-width field (width *w*).** Read *w* bits as unsigned *u*. The value is *u*
  if *u* < 2^(w−1), otherwise *u* − 2^w (two's complement).
- **Offset field (width *w*).** Read *w* bits as unsigned *u*. The value is *u* − 2^(w−1).
- **Byte alignment.** "Align" means: skip forward to the next multiple of 8 bits from the
  start of the frame. If already aligned, skip nothing.
- **Integer arithmetic.** "÷" on non-negative integers means division rounded down. "mod
  2^k" means keep the low *k* bits.
- **Real arithmetic.** All spectral and time-domain arithmetic uses IEEE-754 binary64
  (double) with round-to-nearest, **without fused multiply-add**. Section 12 gives the order
  of operations wherever it affects the last bit.
- **Notation.** *N* is samples per frame (64, 128 or 256). QU means quantization unit.
  Arrays are 0-based.

## 1. Decoding pipeline overview

A stream is configured once by a 4-byte config word (section 2). After that it is a sequence
of fixed-size **superframes**. Each superframe holds 1 or more **frames**. Each frame holds
one **block** per block slot of the channel configuration. A block is a single channel
(mono), a coupled pair (stereo), or a low-frequency-effects channel (LFE).

For each frame, the decoder processes each block in order:

1. Parse the block (sections 5–11). This yields, per channel: integer quantized
   coefficients, precisions and scale factors.
2. Dequantize the coded units (12.1).
3. Stereo blocks: fill the upper units of the non-primary channel from the primary channel
   (intensity stereo, 12.2).
4. Multiply each unit by its scale-factor gain (12.3).
5. If band extension applies, synthesize the upper spectrum (12.4).
6. Inverse MDCT with overlap-add gives *N* PCM samples per channel (12.5).

After all blocks of the frame are done, the samples are rounded, clamped and interleaved
(12.6).

## 2. Config data (4 bytes)

| Bits (from first) | Width | Meaning |
|---|---:|---|
| 0–7 | 8 | Sync byte. Must be 0xFE. |
| 8–11 | 4 | Sample-rate index *R* (table 2.1). |
| 12–14 | 3 | Channel-configuration index *C* (table 2.2). Values 6 and 7 are invalid. |
| 15 | 1 | Must be 0. |
| 16–26 | 11 | Frame-size field *F*. Nominal bytes per frame = *F* + 1 (1..2048). |
| 27–28 | 2 | Superframe index *S*. Frames per superframe = 2^*S*. |
| 29–31 | 3 | Unused. Ignore. |

Derived values:

- Superframe size in bytes = (*F* + 1) × 2^*S*.
- Samples per superframe per channel = *N* × 2^*S*.
- "High-rate mode" is true when *R* ≥ 8.

Worked example: bytes `FE 74 1F F0` give *R* = 7 (48 kHz, *N* = 256), *C* = 2 (stereo),
check bit 0, *F* = 255 (256 bytes per frame), *S* = 2 (4 frames). Each superframe is 1024
bytes and decodes to 1024 samples per channel.

### Table 2.1 — sample-rate index

| *R* | Sample rate (Hz) | log2 *N* | *N* | High-rate mode | Max band count |
|---:|---:|---:|---:|:---:|---:|
| 0 | 11025 | 6 | 64 | no | 8 |
| 1 | 12000 | 6 | 64 | no | 8 |
| 2 | 16000 | 7 | 128 | no | 12 |
| 3 | 22050 | 7 | 128 | no | 12 |
| 4 | 24000 | 7 | 128 | no | 12 |
| 5 | 32000 | 8 | 256 | no | 18 |
| 6 | 44100 | 8 | 256 | no | 18 |
| 7 | 48000 | 8 | 256 | no | 18 |
| 8 | 44100 | 6 | 64 | yes | 8 |
| 9 | 48000 | 6 | 64 | yes | 8 |
| 10 | 64000 | 7 | 128 | yes | 12 |
| 11 | 88200 | 7 | 128 | yes | 12 |
| 12 | 96000 | 7 | 128 | yes | 12 |
| 13 | 128000 | 8 | 256 | yes | 16 |
| 14 | 176400 | 8 | 256 | yes | 16 |
| 15 | 192000 | 8 | 256 | yes | 16 |

Constants that depend only on high-rate mode:

| Constant | Normal | High-rate |
|---|---:|---:|
| Minimum band count (added to every 4-bit band field) | 3 | 1 |
| Maximum extension band | 18 | 16 |
| Largest coded precision that uses Huffman coding | 7 | 1 (Huffman never used) |

### Table 2.2 — channel configuration

Blocks appear in the bitstream in the listed order. Output channels are numbered in the same
order: a stereo block contributes its channel 0, then its channel 1.

| *C* | Blocks (in order) | Output channels | Speaker labels (informative, see 15.9) |
|---:|---|---:|---|
| 0 | mono | 1 | M |
| 1 | mono, mono | 2 | L, R (dual mono) |
| 2 | stereo | 2 | L, R |
| 3 | stereo, mono, LFE, stereo | 6 | L, R, C, LFE, Ls, Rs |
| 4 | stereo, mono, LFE, stereo, stereo | 8 | L, R, C, LFE, Lb, Rb, Ls, Rs |
| 5 | stereo, stereo | 4 | L, R, Lb, Rb |

## 3. Superframes and frames

- A superframe is exactly (*F* + 1) × 2^*S* bytes. The next superframe always starts at that
  boundary.
- Inside a superframe, the 2^*S* frames are stored back to back. Frame *k*+1 starts at the
  byte where frame *k* ended. Frames have variable length. Only parsing tells you where a
  frame ends.
- A frame is the concatenation of its blocks, in configuration order. Every block ends with
  an alignment to a byte boundary (measured from the frame start, which is itself byte
  aligned). The frame's length in bytes is the total after the last block's alignment.
- Bytes after the last frame of a superframe, up to the superframe boundary, are padding.
  Ignore them.
- The decoder keeps a counter of the frame's position in its superframe (0 .. 2^*S* − 1).
  The counter goes up after each frame and wraps to 0 after the last one.
- Huffman decoding may look ahead up to 10 bits. A simple reader may also fetch whole bytes
  past the current position. Give the frame buffer at least 4 readable zero bytes past the
  end of the superframe. Those bytes never affect a valid stream.

## 4. Spectral layout

Each channel has a working spectrum of 256 real values. Only the first *N* values feed the
inverse transform. The rest are scratch space that band extension (12.4) may write.

### 4.1 Quantization units

There are 30 QUs. QU *u* covers coefficients [start(*u*), start(*u*+1)).

| QU | 0–7 | 8–11 | 12–19 | 20–29 |
|---|---|---|---|---|
| Coefficients per QU | 2 | 4 | 8 | 16 |
| Codebook group | 0 | 1 | 2 | 3 |

Start index start(*u*) for *u* = 0..30:
`0 2 4 6 8 10 12 14 16 20 24 28 32 40 48 56 64 72 80 88 96 112 128 144 160 176 192 208 224 240 256`

### 4.2 Bands

The bitstream gives counts in **bands**. Band count *b* maps to a QU count as follows
(*b* = 0..18):

`0 4 8 10 12 13 14 15 16 18 20 21 22 23 24 25 26 28 30`

So band count 18 uses all 30 QUs (256 coefficients). Band count 8 uses 16 QUs (64
coefficients).

## 5. Block syntax

Every block starts with a 2-bit header:

| Width | Field |
|---:|---|
| 1 | *NotFirst*. 0 means this frame is the first frame of its superframe. Call this "first-in-superframe". |
| 1 | *Reuse*. For mono/stereo blocks: 1 = keep the band parameters from the previous frame of this block. For LFE blocks it picks the coefficient precision (section 11). |

Validity:

- If first-in-superframe is set while the superframe position counter is not 0, the frame is
  invalid. The opposite case is not checked.
- In a mono or stereo block, first-in-superframe together with *Reuse* = 1 is invalid.

A **mono or stereo block** continues with these sections, in this order:

1. Band parameters (section 6), only if *Reuse* = 0.
2. Allocation gradient parameters (section 7.1). Always present.
3. Stereo parameters (section 8), stereo blocks only.
4. Band-extension parameters (section 9). Always present (at least 1 bit).
5. For each channel in the block, channel 0 first: scale factors (section 10), then coarse
   spectrum (11.2), then fine spectrum (11.3). The precisions of a channel (7.2) and its
   codebook choices (11.1) are computed after its scale factors are read and before its
   spectrum is read.
6. Align to a byte boundary.

An **LFE block** is described in section 11.4.

## 6. Band parameters

Let *m* be the minimum band count (3, or 1 in high-rate mode).

| Width | Field | Present when |
|---:|---|---|
| 4 | Band count *B* = field + *m*. QU count *Q* = map(*B*) (4.2). | always |
| 4 | Stereo band *Bs* = field + *m*. Stereo QU count *Qs* = map(*Bs*). | stereo blocks |
| 1 | Band extension enabled, *X*. | always |
| 4 | Extension band *Be* = field + *m*. | *X* = 1 |

Derived values:

- Mono blocks: *Qs* = *Q*.
- *E*, the scale-factor unit count: map(*Be*) if *X* = 1, otherwise *Q*.

Validity: *B* ≤ max band count (table 2.1). *Bs* ≤ *B*. If *X* = 1: *B* ≤ *Be* ≤ maximum
extension band. Also, with *X* = 1, *Q* must be between 13 and 20 inclusive (that is, *B*
from 5 to 10), because band extension is only defined for those QU counts (12.4).

These values belong to the block and persist. A block with *Reuse* = 1 uses the values from
the most recent frame that sent them.

## 7. Bit allocation

### 7.1 Gradient parameters

| Width | Field | Present when |
|---:|---|---|
| 2 | Gradient mode *G* (0..3). | always |
| 5 | Start unit *a*. | *G* ≠ 0 |
| 5 | Start value *va*. | *G* ≠ 0 |
| 6 | Start unit *a*. | *G* = 0 |
| 6 | End unit *e* = field + 1. | *G* = 0 |
| 5 | Start value *va*. | *G* = 0 |
| 5 | End value *ve*. | *G* = 0 |
| 4 | Boost count *k*. | always |

When *G* ≠ 0, the end unit is *e* = 31 and the end value is *ve* = 31.

Validity (normative for this spec): *k* ≤ *Q* and *a* ≤ *e* ≤ 31. A block that breaks
either rule is invalid. *a* = *e* is allowed and produces no ramp. Section 15.3 explains
how the reference decoders differ.

**Gradient curve *g*.** Build *g* for every unit index 0..max(*e*, *Q*). (A 48-entry array
covers every case. Only entries 0..*Q*−1 are ever used.)

1. *g*[*i*] = *va* for *i* < *e*. *g*[*i*] = *ve* for *e* ≤ *i* ≤ *Q*.
2. Let *L* = *e* − *a* and *D* = *ve* − *va*. If *L* > 0 and *D* ≠ 0, replace the entries
   *i* = *a* .. *e*−1 with a ramp:
   - Take the length-*L* resampled curve *c_L*: *c_L*[*j*] = T2[(*j* × 48) ÷ *L*] for
     *j* = 0..*L*−1, where T2 is the 48-entry base curve in Appendix A.
   - If *D* > 0: *g*[*i*] = *va* + 1 + ((*c_L*[*i*−*a*] × (*D* − 1)) ÷ 31).
   - If *D* < 0: *g*[*i*] = *va* − 1 − ((*c_L*[*i*−*a*] × (−*D* − 1)) ÷ 31).

   (The reference evaluates the product in double precision and truncates. Because the
   curve values lie between 1 and 30 and 31 is prime, this exact-integer form always gives
   the same result.)

### 7.2 Precision per QU (per channel)

Inputs: the channel's scale factors *sf*[0..*Q*−1] (section 10), the block's gradient *g*,
mode *G* and boost count *k*.

1. **Neighbour mask** *mask*[0..*Q*−1], all starting at 0. For each *i* = 1..*Q*−1, let
   *d* = *sf*[*i*] − *sf*[*i*−1]:
   - if *d* > 1: add min(*d* − 1, 5) to *mask*[*i*];
   - if *d* < −1: add min(−*d* − 1, 5) to *mask*[*i*−1].
2. **Raw precision** *p*[*i*] for *i* < *Q*:
   - *G* = 0: *p* = *sf*[*i*] − *g*[*i*]. The mask is not used.
   - *G* ≠ 0: *p* = *sf*[*i*] + *mask*[*i*] − *g*[*i*]. If *p* > 0, replace it with
     *p* ÷ 2 (*G* = 1), (3*p*) ÷ 8 (*G* = 2), or *p* ÷ 4 (*G* = 3).
3. Clamp: if *p*[*i*] < 1, set it to 1.
4. Boost: add 1 to *p*[*i*] for *i* < *k*.
5. Split: if *p*[*i*] > 15, the fine precision is *pf*[*i*] = *p*[*i*] − 15 and *p*[*i*] = 15.
   Otherwise *pf*[*i*] = 0. (See 15.1 for *p* > 30.)

The **coded precision** of a unit is *P* = *p* + 1 (2..16). *P* is the bit width of each
coarse coefficient and selects a codebook.

## 8. Stereo parameters (stereo blocks only)

| Width | Field |
|---:|---|
| 1 | Primary channel index *pc* (0 or 1). |
| 1 | Signs present *sp*. |
| 1 each | If *sp* = 1: one sign bit *s*[*i*] for each *i* = *Qs* .. *Q*−1, in increasing order. |

If *sp* = 0, all sign bits are 0. Sign bits are only used for units *Qs* .. *Q*−1.

**Coded unit count** per channel: the primary channel codes *Q* units. The other channel
codes *Qs* units. Mono blocks code *Q* units for their only channel (index 0).

## 9. Band-extension parameters

This section always exists. Its layout depends on *X* (section 6) and the block type.

**Band-extension group table.** Indexed by *Q*, valid only for *Q* = 13..20:

| *Q* | Group B start unit | Group C start unit | Extension band class *nb* |
|---:|---:|---:|---:|
| 13 | 16 | 21 | 0 |
| 14 | 18 | 22 | 1 |
| 15 | 20 | 22 | 2 |
| 16 | 21 | 22 | 3 |
| 17 | 21 | 22 | 3 |
| 18 | 23 | 24 | 4 |
| 19 | 23 | 24 | 4 |
| 20 | 24 | 24 | 5 |

(*Q* = 17 and 19 cannot occur, because of the band map in 4.2.) Group A starts at unit *Q*.
The **end unit** is *T* = max(group C start, 22).

**Value layout per (mode, *nb*).** Each channel has a band-extension mode (0..4) and up to 4
unsigned values. Their number and widths are:

| Mode | *nb* = 0 | *nb* = 1 | *nb* = 2 | *nb* = 3 | *nb* = 4 | *nb* = 5 |
|---:|---|---|---|---|---|---|
| 0 | — | — | — | 4 values: 5,4,3,3 bits | 4 values: 4,4,3,4 bits | 2 values: 4,5 bits |
| 1 | — | — | — | none | none | none |
| 2 | — | — | — | 2 values: 6,6 bits | 2 values: 6,6 bits | 1 value: 6 bits |
| 3 | — | — | — | 2 values: 4,4 bits | 2 values: 4,4 bits | 2 values: 4,4 bits |
| 4 | 1 value: 3 bits | 1 value: 3 bits | 1 value: 3 bits | — | — | — |

**Mode field.** Wherever a 2-bit mode field is read: if *nb* > 2, the mode is the field
value. Otherwise the field is read and ignored, and the mode is 4.

**Bitstream layout when *X* = 1:**

| Width | Field | Present when |
|---:|---|---|
| 2 | Mode field for channel 1. | stereo blocks |
| 1 | Ignored. | mono blocks |
| 1 | Extension data present *H*. | always |
| 2 | Mode field for channel 0. | *H* = 1 |
| 5 | Data length *Ld* in bits. | *H* = 1 |
| varies | Channel 0's values in order, then (stereo) channel 1's values in order. Widths from the table above. | *H* = 1 and *Ld* > 0 |

- The values directly follow the length field. *Ld* is not used to skip anything. If the
  values together take more than *Ld* bits, the block is invalid.
- If *Ld* = 0, no values are read. Each channel keeps the values it had from the most recent
  frame that sent them (they start at 0 after a reset). They are used unchanged. If a reused
  value does not fit the current mode's field width, clamp it to the largest value of that
  width (2^w − 1) and log it. This is a deliberate deviation from LibAtrac9; see 15.6.

**Bitstream layout when *X* = 0:**

| Width | Field | Present when |
|---:|---|---|
| 1 | Extension data present *H*. | always |
| 2 | Ignored. | *H* = 1 |
| 5 | Length *Ld*. | *H* = 1 |
| *Ld* | Ignored (skip these bits). | *H* = 1 |

Band extension is applied (12.4) only when *X* = 1 and *H* = 1.

## 10. Scale factors

Each channel of a mono/stereo block codes *E* scale factors, *sf*[0..*E*−1]. Each must be in
0..31. Before decoding, set the whole scale-factor array (31 entries) to 0, so units ≥ *E*
read as 0. After a successful decode, copy the array into the channel's **previous scale
factors**.

Each channel starts with a 2-bit **method field**. Its meaning depends on the channel index
within the block (mono blocks and dual-mono blocks always use the channel 0 column):

| Field | Channel 0 | Channel 1 |
|---:|---|---|
| 0 | Method A | Method A |
| 1 | Method B | Method C, reference = channel 0's current scale factors, reference length *E* |
| 2 | Method C, reference = own previous, reference length *Ep* | Method D, reference = channel 0's current scale factors, reference length *E* |
| 3 | Method D, reference = own previous, reference length *Ep* | Method C, reference = own previous, reference length *Ep* |

*Ep* is the block's *E* from its previous frame (0 after a reset). Methods that use "own
previous" are invalid in a first-in-superframe block.

Huffman codebooks U1..U6 (unsigned) and S2..S5 (signed) are in Appendix B. A signed codebook
with *V*-bit symbols gives the two's-complement value of the symbol index (for example in
S2, symbols 0,1,2,3 mean 0,1,−2,−1).

**Method A (delta coding with weight curve).**

| Width | Field |
|---:|---|
| 3 | Weight-curve index *wi* (curves in table T1). |
| 5 | Base *β*. |
| 2 | Width *w* = field + 3 (3..6). |
| *w* | *sf*[0]. |
| Huffman, *E*−1 times | Codebook U*w*. Delta *δ*. *sf*[*i*] = (*sf*[*i*−1] + *δ*) mod 2^*w* for *i* = 1..*E*−1. |

Then, for every *i* < *E*: *sf*[*i*] = *sf*[*i*] + *β* − T1[*wi*][*i*].

**Method B (fixed-width offset).**

| Width | Field |
|---:|---|
| 2 | Width *w* = field + 2 (2..5). |
| 5 | Base *β*. Present only if *w* < 5. Otherwise *β* = 0. |
| *w*, *E* times | *sf*[*i*] = *β* + field. |

**Method C (difference from reference *r*, reference length *n_r*).**

| Width | Field |
|---:|---|
| 2 | Width *w* = field + 2 (2..5). |
| Huffman, *n* times | *n* = min(*E*, *n_r*). Codebook S*w*. Signed difference *δ*. *sf*[*i*] = (*r*[*i*] + *δ*) mod 32. |
| 5, (*E*−*n*) times | *sf*[*i*] for *i* = *n*..*E*−1, read directly. |

**Method D (delta coding plus reference *r*, reference length *n_r*).**

| Width | Field |
|---:|---|
| 5 | Offset field: base *β* = field − 16. |
| 2 | Width *w* = field + 1 (1..4). |
| *w* | First delta value *t*[0]. **Always read, even if *n* = 0.** |
| Huffman, *n*−1 times | *n* = min(*E*, *n_r*). Codebook U*w*. *t*[*i*] = (*t*[*i*−1] + *δ*) mod 2^*w* for *i* = 1..*n*−1. |
| 5, (*E*−*n*) times | *sf*[*i*] for *i* = *n*..*E*−1, read directly. |

For *i* < *n*: *sf*[*i*] = *t*[*i*] + *β* + *r*[*i*].

After any method, the block is invalid if any *sf*[*i*] (*i* < *E*) is outside 0..31.

## 11. Spectrum coding

### 11.1 Codebook-set choice (normal-rate mode only)

Each coded unit gets a codebook set, 0 or 1. Let *n* be the channel's coded unit count. All
units start at set 0. If *n* ≤ 1 or high-rate mode is on, stop there. Otherwise:

- For this step only, treat *sf*[*n*] as equal to *sf*[*n*−1].
- Average: if *n* > 12, *avg* = (*sf*[0] + … + *sf*[11] + 6) ÷ 12. Otherwise *avg* = 0.
- First rule, for *i* = 8..*n*−1: with *prev* = *sf*[*i*−1], *next* = *sf*[*i*+1], *cur* =
  *sf*[*i*]: choose set 1 if *cur* − min(*prev*, *next*) ≥ 3, or if
  2·*cur* − *prev* − *next* ≥ 3.
- Second rule, for *i* = 12..*n*−1, only units still at set 0: choose set 1 if
  *cur* − min(*prev*, *next*) ≥ 2 and *cur* ≥ *avg* − (1 if the unit has 16 coefficients,
  else 0).

### 11.2 Coarse coefficients

For each coded unit *u* = 0..*n*−1, in order, with coded precision *P* = *p*[*u*] + 1:

- **Huffman path** (*P* ≤ the Huffman limit from table 2.1, so normal-rate mode only, *P* in
  2..7): use the spectrum codebook (set = 11.1 choice, coded precision = *P*, group = the
  unit's codebook group from 4.1). Each symbol packs *vc* values of *P* bits each. Read
  (coefficient count ÷ *vc*) symbols. Each symbol's index fills the next *vc*
  coefficients: the lowest *P* bits are the first coefficient, the next *P* bits the second,
  and so on. Each *P*-bit piece is read as two's complement.
  - *vc* is 2 for *P* = 2 in group 0, 4 for *P* = 2 in groups 1–3, 2 for *P* = 3 and 4, and
    1 for *P* ≥ 5. Appendix B lists *vc* for every codebook.
  - Set 1 has no group-0 codebooks. That case never happens, because group 0 means units
    0–7 and set 1 is only chosen from unit 8 up.
- **Fixed-width path** (otherwise): each coefficient of the unit is a signed fixed-width
  field of *P* bits.

Coefficients of units not coded for this channel are 0.

### 11.3 Fine coefficients

After all coarse coefficients of the channel: for each coded unit *u* = 0..*n*−1 with
*pf*[*u*] > 0, each coefficient of the unit has a signed fixed-width field of
*pf*[*u*] + 1 bits. Other fine coefficients are 0.

### 11.4 LFE block

After the 2-bit header (section 5):

- *Q* = 2 (coefficients 0..3).
- Two 5-bit scale factors, *sf*[0] then *sf*[1]. All other entries are 0.
- Precision *p* = 8 if the header's *Reuse* bit is 1, otherwise 4. *pf* = 0.
- Four coarse coefficients (two per unit), each a signed fixed-width field of *p* + 1 bits
  (9 or 5). See 15.2.
- Align to a byte boundary.

There is no gradient, stereo, band extension, Huffman or fine data. LFE blocks do not change
the "previous scale factors" or *Ep* state. The first-in-superframe check of section 5
applies to LFE blocks too.

## 12. Reconstruction

Process each block fully before the next one. All arithmetic is double precision.

### 12.1 Dequantization

Clear the channel's 256-value spectrum *x* to 0. For each coded unit *u* and each
coefficient *j* in it:

*x*[*j*] = (*q*[*j*] × step[*p*[*u*]]) + (*qf*[*j*] × fstep[*pf*[*u*]])

Each product is rounded separately, then the two are added. *q* and *qf* are the coarse and
fine integers. The step and fstep tables are in table T3 (indexed by the precision *p*, not
by *P*). Use the table values exactly. They are 2/(2^(i+1) − 1) and 2/(65535·(2^(i+1) − 1)),
but fstep[5] is one unit in the last place below the correctly rounded value of its formula.

### 12.2 Intensity stereo (stereo blocks with *Qs* < *Q*)

Let *src* be the primary channel's spectrum and *dst* the other channel's spectrum. For each
unit *u* = *Qs*..*Q*−1 and each coefficient *j* in it: *dst*[*j*] = −*src*[*j*] if sign bit
*s*[*u*] = 1, otherwise *dst*[*j*] = *src*[*j*]. This happens **before** scale factors are
applied, so each channel then scales the copied values with its **own** scale factors.

### 12.3 Scale-factor gain

For every channel and every unit *u* = 0..*Q*−1 (the block's *Q*, not the coded count), multiply
each coefficient of *u* by 2^(*sf*[*u*] − 15). This is exact in binary floating point.

### 12.4 Band extension (when *X* = 1 and *H* = 1)

Apply to each channel of the block separately, using that channel's mode, values, scale
factors and noise generator. Let *A* = *Q* (group A start unit), let *Bu* and *Cu* be the
group B and C start units from section 9's table, and let *T* = max(*Cu*, 22). Convert units
to coefficient indices: *a* = start(*A*), *b* = start(*Bu*), *c* = start(*Cu*),
*t* = start(*T*).

**Step 1 — mirror.** Do these three copies in this order. Each copy reads values that
earlier copies may have written:

- for *i* = 0..*b*−*a*−1: *x*[*a*+*i*] = *x*[*a*−1−*i*];
- for *i* = 0..*c*−*b*−1: *x*[*b*+*i*] = *x*[*b*−1−*i*];
- for *i* = 0..*t*−*c*−1: *x*[*c*+*i*] = *x*[*c*−1−*i*].

**Step 2 — shape, by mode.** Write V0..V3 for the channel's values.

- **Mode 0.** Build per-unit gains *γ*[0..*T*−*A*−1]:
  - *nb* = 3 (table T4): *γ*0 = row0[V0], *γ*1 = row1[V0], *γ*2 = row2[V1], *γ*3 = row3[V2],
    *γ*4 = row4[V3].
  - *nb* = 4 (table T5): same pattern as *nb* = 3, using T5's rows.
  - *nb* = 5 (table T6): *γ*0 = row0[V0], *γ*1 = row1[V1], *γ*2 = row2[V1].
  - Then the last gain *γ*[*T*−*A*−1] = 2^(*sf*[*A*] − 15). (*sf*[*A*] is the first scale factor
    above the coded band. It is 0 if *E* ≤ *A*.)
  - Replace the coefficients of unit *T*−1 with noise (below).
  - Then multiply every coefficient of unit *A*+*i* by *γ*[*i*], for *i* = 0..*T*−*A*−1.
- **Mode 1.** *γ*[*i*] = 2^(*sf*[*A*+*i*] − 15) for *i* = 0..*T*−*A*−1. Scale factors at or
  above *E* are 0. Replace coefficients *a*..*t*−1 with noise, then multiply unit by unit
  as in mode 0.
- **Mode 2.** Multiply *x*[*a*..*b*−1] by T7[V0] and *x*[*b*..*c*−1] by T7[V1]. Coefficients
  *c*..*t*−1 keep their mirrored values without scaling (see 15.7).
- **Mode 3.** Let *ρ* = 2^(T9[V1]) (double-precision power function) and *σ* = T8[V0]. For
  *j* = *a*, *a*+1, …, *t*−1 in order: first *σ* = *σ* × *ρ*, then *x*[*j*] = *x*[*j*] × *σ*.
- **Mode 4.** Let *μ* = T10[V0]. Multiply *x*[*a*..*b*−1] by 0.7079468 × *μ*,
  *x*[*b*..*c*−1] by 0.5011902 × *μ*, and *x*[*c*..*t*−1] by 0.3548279 × *μ*. (Each gain is
  computed once, as the decimal constant parsed to a double times *μ*.)

**Noise generator.** Each channel slot (block index, channel index) has its own 16-bit
generator. It has four 16-bit state words (*sA*, *sB*, *sC*, *sD*) and an "initialized"
flag. It is seeded the first time that channel needs noise after a reset. After that it is
never reseeded.

- Seed: *z* = (543 × (*sf*[8] + *sf*[12] + *sf*[15] + 1)) mod 2^16, using the channel's
  current-frame scale factors. Let *v* = 0x4D93 × (*z* XOR (*z* >> 14)). Set *sA* = (3 − *v*),
  *sB* = (2 − *v*), *sC* = (1 − *v*), *sD* = (0 − *v*), each mod 2^16.
- Next output: *τ* = (*sD* XOR (*sD* << 5)) mod 2^16. Then shift the words: new *sD* = old
  *sC*, new *sC* = old *sB*, new *sB* = old *sA*. Then new *sA* = *τ* XOR old *sA* XOR
  ((*τ* XOR (old *sA* >> 5)) >> 4), mod 2^16. The output is the new *sA*.
- A noise coefficient is ((*out* / 65535.0) × 2.0) − 1.0, in that order. Coefficients are
  filled in increasing index order, one output each.

Only the first *N* coefficients matter afterwards. For *N* = 64 or 128, band extension may
write beyond *N*. That is harmless, but the noise generator must still advance once for
every noise coefficient, including those beyond *N*.

### 12.5 Inverse MDCT and overlap

**Transform.** *y* is the unnormalized DCT-IV of the first *N* spectral values *x*:

*y*[*k*] = Σ_{*n*=0}^{*N*−1} *x*[*n*] · cos(π/*N* · (*n* + ½) · (*k* + ½)), *k* = 0..*N*−1.

There is no scale factor. The output is directly in 16-bit sample units.

**Windows.** For *n* = 0..*N*−1:

- *w*[*n*] = (sin(π · ((*n* + 0.5)/*N* − 0.5)) + 1.0) × 0.5
- *W*[*n*] = *w*[*n*] / (*w*[*N*−1−*n*]² + *w*[*n*]²). The denominator is two products added
  in that order.

Extend *W* to 2*N* entries: *v*[*n*] = *W*[*n*] for *n* < *N*, and *v*[*n*] = *W*[2*N*−1−*n*]
for *N* ≤ *n* < 2*N*.

**Time-domain unfolding** (2*N* values *z* from *y*):

- *z*[*n*] = *y*[*N*/2 + *n*] for 0 ≤ *n* < *N*/2
- *z*[*n*] = −*y*[3*N*/2 − 1 − *n*] for *N*/2 ≤ *n* < 3*N*/2
- *z*[*n*] = −*y*[*n* − 3*N*/2] for 3*N*/2 ≤ *n* < 2*N*

**Overlap-add.** Each channel keeps an overlap buffer *O* of *N* values (all 0 after a
reset). The frame's output is:

*pcm*[*n*] = (*v*[*n*] · *z*[*n*]) + *O*[*n*], for *n* = 0..*N*−1.

Then update *O*[*n*] = *v*[*N*+*n*] · *z*[*N*+*n*].

Each product is rounded separately. The current-frame product is the left operand of the
addition.

**Reference evaluation order of the DCT-IV (informative, for bit-exactness).** The reference
uses this radix-2 factorization. Let *N* = 2^*L*, and define angle *θ_S*(*i*) =
π · (4*i* + 1) / (4*S*). All sines and cosines are double-precision values of those angles.

1. Pre-rotation. For *i* = 0..*N*/2−1, let *α* = *x*[2*i*], *β* = *x*[*N*−1−2*i*],
   *θ* = *θ_N*(*i*). Set *t*[2*i*] = *α*·cos *θ* + *β*·sin *θ* and
   *t*[2*i*+1] = *α*·sin *θ* − *β*·cos *θ*.
2. Butterfly stages *s* = 0..*L*−2. Treat *t* as *N*/2 pairs, pair *f* being
   (*t*[2*f*], *t*[2*f*+1]). In stage *s* the pairs form 2^*s* consecutive groups of
   *G* = 2^(*L*−1−*s*) pairs, with half-size *h* = *G*/2. For every group with first pair
   *g0* and every *i* = 0..*h*−1, take front pair *F* = *g0* + *i* = (*p*, *q*) and back pair
   *K* = *F* + *h* = (*r*, *u*). Let *α* = *p* − *r*, *β* = *q* − *u*, *θ* = *θ_h*(*i*). Set
   *F* = (*p* + *r*, *q* + *u*) and *K* = (*α*·cos *θ* + *β*·sin *θ*,
   *α*·sin *θ* − *β*·cos *θ*).
3. Output permutation: *y*[*k*] = *t*[*π*(*k*)], where *π*(*k*) is the *L*-bit bit-reversal
   of (*k* XOR (*k* >> 1)).

Any exact DCT-IV meets this specification to within ±1 output LSB. Using the order above
with double precision and no FMA should match the reference bit for bit, apart from
differences in the platform's sin/cos (section 13).

### 12.6 Output

For each sample, convert the double *pcm* value to an integer: floor(*pcm* + 0.5), with the
addition done in double. Clamp to −32768..32767. Output is interleaved, frame by frame:
sample 0 of every channel in channel order (table 2.2), then sample 1, and so on. A
superframe gives *N* × 2^*S* samples per channel. A float output would be *pcm* / 32768
(informative).

## 13. Conformance notes

- The reference computes in double precision and rounds only at the 16-bit output.
  Different sin/cos implementations (in the transform tables and windows), a different
  `pow` (band-extension mode 3), or a different DCT-IV algorithm can change a result
  that sits within a few ULP of a .5 boundary. That gives at most a ±1 LSB difference, and
  rarely. Treat ±1 LSB as conformant and exact equality as the goal.
- The integer stage (sections 5–11 and the generator in 12.4) has no tolerance. Any
  difference there is a bug.
- For unit tests without game audio, build synthetic frames bit by bit from sections 5–11.
  Mono with *G* = 0 and Method B scale factors is the simplest first target. Then check
  dequantization and the transform against the formulas above.

## 14. Decoder state

**Persists from frame to frame** (until a reset):

| Scope | State |
|---|---|
| Stream | Superframe position counter. |
| Each mono/stereo block | Band parameters *B*, *Bs*, *X*, *Be* and the derived *Q*, *Qs*, *E*. *Ep* (the previous frame's *E*). |
| Each channel of a mono/stereo block | Previous scale factors (31 values). Band-extension values V0..V3. Noise generator state and its initialized flag. Overlap buffer *O*. |
| LFE channel | Overlap buffer *O* only. |

**Re-read in every frame:** block header, gradient parameters, stereo primary/signs, the
band-extension modes and presence flag, scale factors, spectra.

**Reset** (decoder initialization, or a seek to a new superframe boundary that restarts
decoding) sets everything above to zero: overlap buffers, previous scale factors, *Ep*,
band-extension values, band parameters, the position counter. It also marks every noise
generator as uninitialized. The first output frame after a reset therefore overlaps with
silence. Removing encoder delay is the container's job, not the decoder's. A *Reuse* = 1
block before any band parameters were sent after a reset should be rejected.

## 15. Open questions and source disagreements

1. **Precision above 30.** With *G* = 0, raw precision can reach 32 (scale factor 31,
   gradient 0, plus the boost). With *G* ≠ 0 it cannot exceed 19. Above 30, the fine
   precision is greater than 15. LibAtrac9 then indexes past its 16-entry
   fine-step table and reads fields wider than 16 bits. FFmpeg caps the fine precision at
   15 (and the field width at 16). Recommendation: cap at 15, as FFmpeg does, and log it.
   Real encoder output probably never reaches this.
2. **LFE coefficient sign.** LibAtrac9 reads LFE coefficients as signed. FFmpeg reads them as
   unsigned. This spec follows LibAtrac9, which makes physical sense. Not confirmed against
   Sony output.
3. **Gradient unit bounds.** The reference decoders disagree:
   - LibAtrac9 C accepts start 0..47 and end up to 47, provided start ≤ end. Its gradient
     array has 31 entries, so end > 31 writes out of bounds.
   - LibAtrac9 C# rejects start 0. It throws for end > 31, because of its 31-entry array.
   - FFmpeg requires start < end ≤ 31.

   This spec (7.1) adopts *a* ≤ *e* ≤ 31 and accepts start 0. Unresolved: whether a = e
   (possible when *G* ≠ 0 with start 31) and start 0 are valid in Sony's decoder.
4. **Method C wrap.** LibAtrac9 wraps reference + difference modulo 32. FFmpeg does not
   wrap, and so rejects values outside 0..31. Valid streams should never wrap. This spec
   follows LibAtrac9.
5. **Superframe index.** FFmpeg rejects odd *S* (2 or 8 frames per superframe). LibAtrac9
   accepts any *S*. Real streams appear to use *S* = 0 or 2.
6. **Band-extension values when *Ld* = 0.** Both sources reuse the previous values.
   - FFmpeg saturates each one to the current field width (values above 2^w − 1 become
     2^w − 1).
   - LibAtrac9 uses them unchanged. Its gain tables are padded, so a too-large index either
     reads a padding 0.0 or reads out of bounds.
   - This spec chooses FFmpeg's saturation (section 9). That deviates from LibAtrac9 only
     when the mode changed between frames and the frame sent no values, which a sane
     encoder should never produce.
7. **Mode 2 upper range.** In band-extension mode 2, coefficients *c*..*t*−1 are mirrored but
   never scaled. Both sources do this. It may be an original-codec quirk or a shared
   mistake.
8. **Noise generator.** FFmpeg uses an unrelated Gaussian generator. More generally, FFmpeg
   is not a bit-exact reference at all: its whole pipeline is single-precision float. The generator in 12.4 comes from LibAtrac9 and is believed
   to match Sony's decoder, but that is unverified here. Also unverified: whether Sony
   reseeds per stream, per reset, or per superframe. This spec seeds once per reset.
9. **Channel order and speaker meaning.** Output order equals block order (both sources).
   The speaker labels in table 2.2 come from FFmpeg's channel layouts. For 7.1, whether
   block 3 is back and block 4 side (FFmpeg) or the reverse is unconfirmed. How libSceAjm
   orders and formats its output buffer (int16 or float, interleaved or planar) must be
   settled from the PS4 API side, not from this codec spec.
10. **Reset semantics in libSceAjm.** Which of the section 14 state a libSceAjm "reset" or
    "flush" clears is unknown. FFmpeg's flush clears only the overlap buffers. LibAtrac9
    has no reset other than re-initialization.
11. **Invalid input behaviour.** The validity rules here follow the reference decoders. What
    Sony's decoder outputs for an invalid frame (silence, repeat, or error) is unknown.
12. **Container.** In `.at9` files, the 4-byte config appears inside the WAVE format
    extension, and the encoder delay and sample count appear in the `fact` chunk. This is
    background only. For libSceAjm, the config comes from the job parameters.
13. **Checks only LibAtrac9 makes.** FFmpeg does not check that band-extension values fit
    within *Ld*, that *Be* ≤ the maximum extension band, or that the NotFirst bit matches
    the frame's position in the superframe. This spec keeps all three of LibAtrac9's
    checks. Whether Sony's decoder rejects such frames is unknown.

---

## Appendix A — Constant tables

All values are given in decimal. Parse real values as IEEE-754 doubles (round to nearest).
Band-extension row *r* is indexed by the value named in 12.4. Each row lists only the
entries reachable by its index width.

### T1. Scale-factor weight curves (8 curves, indexed by quantization unit 0..31)

```
curve 0:  0  0  0  1  1  2  2  2  2  2  2  3  2  3  3  4  4  4  4  4  4  5  5  6  6  7  7  8 10 12 12 12
curve 1:  3  2  2  1  1  1  1  1  0  1  1  1  0  0  0  1  0  1  1  1  1  1  1  2  3  3  4  5  7 10 10 10
curve 2:  0  2  4  5  6  6  6  6  6  6  6  6  6  6  6  6  6  6  6  6  6  6  6  7  7  7  7  8  9 12 12 12
curve 3:  0  1  1  2  2  2  3  3  3  3  3  4  4  4  5  5  5  6  6  6  6  7  8  8 10 11 11 12 13 13 13 13
curve 4:  0  2  2  3  3  4  4  5  4  5  5  5  5  6  7  8  8  8  8  9  9  9 10 10 11 12 12 13 13 14 14 14
curve 5:  1  1  0  0  0  0  1  0  0  1  1  1  1  1  2  2  2  2  2  3  3  3  4  4  5  6  7  7  9 11 11 11
curve 6:  0  5  8 10 11 11 12 12 12 13 13 13 13 13 13 13 13 13 13 13 13 13 13 13 12 12 12 12 13 15 15 15
curve 7:  0  2  3  4  5  6  6  7  7  8  8  8  9  9 10 10 10 11 11 11 11 11 11 12 12 12 12 13 13 15 15 15
```

### T2. Allocation base curve (48 entries)

```
  0:  1   1   1   1   2   2   2   2   3   3   3   4   4   5   5   6
 16:  7   8   9  10  11  12  13  15  16  18  19  20  21  22  23  24
 32: 25  26  26  27  27  28  28  28  29  29  29  29  30  30  30  30
```

### T3. Dequantization step sizes (IEEE-754 double, shortest decimal that round-trips exactly)

| index | coarse step | fine step |
|---:|---|---|
| 0 | 2.0 | 3.0518043793392844e-05 |
| 1 | 0.6666666666666666 | 1.017268126446428e-05 |
| 2 | 0.2857142857142857 | 4.359720541913263e-06 |
| 3 | 0.13333333333333333 | 2.034536252892856e-06 |
| 4 | 0.06451612903225806 | 9.844530255933176e-07 |
| 5 | 0.031746031746031744 | 4.844133935459181e-07 |
| 6 | 0.015748031496062992 | 2.402995574282901e-07 |
| 7 | 0.00784313725490196 | 1.1967860311134448e-07 |
| 8 | 0.003913894324853229 | 5.972219920429128e-08 |
| 9 | 0.0019550342130987292 | 2.983190986646417e-08 |
| 10 | 0.0009770395701025891 | 1.4908668194134265e-08 |
| 11 | 0.0004884004884004884 | 7.452513746860279e-09 |
| 12 | 0.00024417043096081065 | 3.7258019525568114e-09 |
| 13 | 0.00012207776353537203 | 1.8627872668859698e-09 |
| 14 | 6.103701895199438e-05 | 9.313652086975568e-10 |
| 15 | 3.0518043793392844e-05 | 4.656754984877217e-10 |

### T4. Band-extension mode 0 tables for 3 extension bands

Row 0 (32 entries):

```
  0: 0.000000e+00  1.988220e-01  2.514343e-01  2.960510e-01  3.263550e-01  3.771362e-01  3.786926e-01  4.540405e-01
  8: 4.877625e-01  5.262451e-01  5.447083e-01  5.737000e-01  6.212158e-01  6.222839e-01  6.560974e-01  6.896667e-01
 16: 7.555542e-01  7.677917e-01  7.918091e-01  7.971497e-01  8.188171e-01  8.446045e-01  9.790649e-01  9.822083e-01
 24: 9.846191e-01  9.859314e-01  9.863586e-01  9.863892e-01  9.873352e-01  9.881287e-01  9.898682e-01  9.913330e-01
```

Row 1 (32 entries):

```
  0: 0.000000e+00  9.982910e-01  7.592773e-02  7.179565e-01  9.851379e-01  5.340271e-01  9.013672e-01  6.349182e-01
  8: 7.226257e-01  1.948547e-01  7.628174e-01  9.873657e-01  8.112183e-01  2.715454e-01  9.734192e-01  1.443787e-01
 16: 4.640198e-01  3.249207e-01  3.790894e-01  8.276367e-02  5.954590e-01  2.864380e-01  9.806824e-01  7.929077e-01
 24: 6.292114e-01  4.887085e-01  2.905273e-01  1.301880e-01  3.140869e-01  5.482483e-01  4.210815e-01  1.182861e-01
```

Row 2 (16 entries):

```
  0: 0.000000e+00  3.155518e-02  8.581543e-02  1.364746e-01  1.858826e-01  2.368469e-01  2.888184e-01  3.432617e-01
  8: 4.012451e-01  4.623108e-01  5.271301e-01  5.954895e-01  6.681213e-01  7.448425e-01  8.245239e-01  9.097290e-01
```

Row 3 (8 entries):

```
  0: 0.000000e+00  4.418945e-02  1.303711e-01  2.273560e-01  3.395996e-01  4.735718e-01  6.267090e-01  8.003845e-01
```

Row 4 (8 entries):

```
  0: 0.000000e+00  2.804565e-02  9.683228e-02  1.849976e-01  3.005981e-01  4.470520e-01  6.168518e-01  8.007813e-01
```

### T5. Band-extension mode 0 tables for 4 extension bands

Row 0 (16 entries):

```
  0: 0.000000e+00  2.708740e-01  3.479614e-01  3.578186e-01  5.083618e-01  5.299072e-01  5.819092e-01  6.381836e-01
  8: 7.276917e-01  7.595520e-01  7.878723e-01  9.707336e-01  9.713135e-01  9.736023e-01  9.759827e-01  9.832458e-01
```

Row 1 (16 entries):

```
  0: 0.000000e+00  2.330627e-01  5.891418e-01  7.170410e-01  2.036438e-01  1.613464e-01  6.668701e-01  9.481201e-01
  8: 9.769897e-01  5.111694e-01  3.522644e-01  8.209534e-01  2.933960e-01  9.757690e-01  5.289917e-01  4.372253e-01
```

Row 2 (16 entries):

```
  0: 0.000000e+00  4.360962e-02  1.056519e-01  1.590576e-01  2.078857e-01  2.572937e-01  3.082581e-01  3.616028e-01
  8: 4.191589e-01  4.792175e-01  5.438538e-01  6.125183e-01  6.841125e-01  7.589417e-01  8.365173e-01  9.148254e-01
```

Row 3 (8 entries):

```
  0: 0.000000e+00  4.074097e-02  1.164551e-01  2.077026e-01  3.184509e-01  4.532166e-01  6.124268e-01  7.932129e-01
```

Row 4 (16 entries):

```
  0: 0.000000e+00  8.880615e-03  2.932739e-02  5.593872e-02  8.825684e-02  1.259155e-01  1.721497e-01  2.270813e-01
  8: 2.901611e-01  3.579712e-01  4.334106e-01  5.147095e-01  6.023254e-01  6.956177e-01  7.952881e-01  8.977356e-01
```

### T6. Band-extension mode 0 tables for 5 extension bands

Row 0 (16 entries):

```
  0: 0.000000e+00  7.379150e-02  1.806335e-01  2.687073e-01  3.407898e-01  4.047546e-01  4.621887e-01  5.168762e-01
  8: 5.703125e-01  6.237488e-01  6.763611e-01  7.288208e-01  7.808533e-01  8.337708e-01  8.874512e-01  9.418030e-01
```

Row 1 (32 entries):

```
  0: 0.000000e+00  7.980347e-02  1.615295e-01  1.665649e-01  1.822205e-01  2.185669e-01  2.292175e-01  2.456665e-01
  8: 2.666321e-01  3.306580e-01  3.330688e-01  3.765259e-01  4.085083e-01  4.400024e-01  4.407654e-01  4.817505e-01
 16: 4.924011e-01  5.320740e-01  5.893860e-01  6.131287e-01  6.212463e-01  6.278076e-01  6.308899e-01  7.660828e-01
 24: 7.850647e-01  7.910461e-01  7.929382e-01  8.038330e-01  9.834900e-01  9.846191e-01  9.852295e-01  9.862671e-01
```

Row 2 (32 entries):

```
  0: 0.000000e+00  6.084290e-01  3.672791e-01  3.151855e-01  1.488953e-01  2.571716e-01  5.103455e-01  3.311157e-01
  8: 5.426025e-02  4.254456e-01  7.998352e-01  7.873230e-01  5.418701e-01  2.925110e-01  8.468628e-02  1.410522e-01
 16: 9.819641e-01  9.609070e-01  3.530884e-02  9.729004e-02  5.758362e-01  9.941711e-01  7.215576e-01  7.183228e-01
 24: 2.028809e-01  9.588623e-02  2.032166e-01  1.338806e-01  5.003357e-01  1.874390e-01  9.804993e-01  1.107788e-01
```

### T7. Band-extension mode 2 scale table (64 entries)

```
  0: 4.272461e-04  1.312256e-03  2.441406e-03  3.692627e-03  4.913330e-03  6.134033e-03  7.507324e-03  8.972168e-03
  8: 1.049805e-02  1.223755e-02  1.406860e-02  1.599121e-02  1.800537e-02  2.026367e-02  2.264404e-02  2.517700e-02
 16: 2.792358e-02  3.073120e-02  3.344727e-02  3.631592e-02  3.952026e-02  4.275513e-02  4.608154e-02  4.968262e-02
 24: 5.355835e-02  5.783081e-02  6.195068e-02  6.677246e-02  7.196045e-02  7.745361e-02  8.319092e-02  8.993530e-02
 32: 9.759521e-02  1.056213e-01  1.138916e-01  1.236267e-01  1.348267e-01  1.470337e-01  1.603394e-01  1.755676e-01
 40: 1.905823e-01  2.071228e-01  2.245178e-01  2.444153e-01  2.658997e-01  2.897644e-01  3.146057e-01  3.450012e-01
 48: 3.766174e-01  4.122620e-01  4.505615e-01  4.893799e-01  5.305481e-01  5.731201e-01  6.157837e-01  6.580811e-01
 56: 6.985168e-01  7.435303e-01  7.865906e-01  8.302612e-01  8.718567e-01  9.125671e-01  9.575806e-01  9.996643e-01
```

### T8. Band-extension mode 3 initial-scale table (16 entries)

```
  0: 3.491211e-01  5.371094e-01  6.782227e-01  7.910156e-01  9.057617e-01  1.024902e+00  1.156250e+00  1.290527e+00
  8: 1.458984e+00  1.664551e+00  1.929688e+00  2.278320e+00  2.831543e+00  3.659180e+00  5.257813e+00  8.373047e+00
```

### T9. Band-extension mode 3 rate-exponent table (16 entries)

```
  0: -2.913818e-01  -2.541504e-01  -1.664429e-01  -1.476440e-01  -1.342163e-01  -1.220703e-01  -1.117554e-01  -1.026611e-01
  8: -9.436035e-02  -8.483887e-02  -7.476807e-02  -6.304932e-02  -4.492188e-02  -2.447510e-02  +1.831055e-04  +4.174805e-02
```

### T10. Band-extension mode 4 multiplier table (8 entries)

```
  0: 3.610229e-02  1.260681e-01  2.227478e-01  3.338318e-01  4.662170e-01  6.221313e-01  7.989197e-01  9.939575e-01
```

## Appendix B — Huffman codebooks

Format: each line starts with the index of its first symbol, followed by the codes of
consecutive symbols. A code is written as a binary string, first transmitted bit on the left;
its length is the code length. `-` means the symbol has no code (it can never be decoded).
All codebooks are complete prefix codes: read bits until they match exactly one code.

- **U1–U6** (unsigned scale-factor deltas): the symbol index is the value (0 .. 2^k − 1).
- **S2–S5** (signed scale-factor differences): the symbol index is a k-bit two's-complement
  value.
- **Spectrum codebooks**: "set" is the codebook set from 11.1, "coded precision" is *P*,
  "group" is the QU codebook group from 4.1. The symbol index packs "values per symbol"
  coefficients, each "bits per value" wide (= *P*), first coefficient in the least
  significant bits. Each piece is two's complement.

#### Scale-factor codebook U1 (unsigned, 1-bit values)

Symbols: 2. Values per symbol: 1. Bits per value: 1. Longest code length: 1.

```
  0: 0 1
```

#### Scale-factor codebook U2 (unsigned, 2-bit values)

Symbols: 4. Values per symbol: 1. Bits per value: 2. Longest code length: 3.

```
  0: 0 110 111 10
```

#### Scale-factor codebook U3 (unsigned, 3-bit values)

Symbols: 8. Values per symbol: 1. Bits per value: 3. Longest code length: 6.

```
  0: 00 01 1110 111110 111111 11110 110 10
```

#### Scale-factor codebook U4 (unsigned, 4-bit values)

Symbols: 16. Values per symbol: 1. Bits per value: 4. Longest code length: 8.

```
  0: 01 10 0000 00110 001111 0010011 00100011 00100100
  8: 00100101 00100010 00100001 00100000 001110 00101 0001 11
```

#### Scale-factor codebook U5 (unsigned, 5-bit values)

Symbols: 32. Values per symbol: 1. Bits per value: 5. Longest code length: 8.

```
  0: 10 001 111 1101 01100 11000 011011 0100001
  8: 0111111 01101010 01101011 01101000 01110011 01111001 01111100 01111101
 16: 01111010 01111011 01111000 01110010 01000100 01000101 01000111 01000110
 24: 01101001 0111000 0100000 011101 11001 01001 0101 000
```

#### Scale-factor codebook U6 (unsigned, 6-bit values)

Symbols: 64. Values per symbol: 1. Bits per value: 6. Longest code length: 8.

```
  0: 000 001 0100 0101 10010 10011 101110 101111
  8: 110000 1100110 1100111 11010110 11010111 11011000 11011001 11011010
 16: 11011011 11011100 11011101 11011110 11011111 11100000 11100001 11100010
 24: 11100011 11100100 11100101 11100110 11100111 11101000 11101001 11101010
 32: 11101011 11101100 11101101 11101110 11101111 11110000 11110001 11110010
 40: 11110011 11110100 11110101 11110110 11110111 11111000 11111001 11111010
 48: 11111011 11111100 11111101 11111110 11111111 1101000 1101001 1101010
 56: 110001 110010 10100 10101 10110 0110 0111 1000
```

#### Scale-factor codebook S2 (signed, 2-bit two's-complement values)

Symbols: 4. Values per symbol: 1. Bits per value: 2. Longest code length: 2.

```
  0: 0 11 - 10
```

#### Scale-factor codebook S3 (signed, 3-bit two's-complement values)

Symbols: 8. Values per symbol: 1. Bits per value: 3. Longest code length: 6.

```
  0: 1 000 00100 001011 - 001010 0011 01
```

#### Scale-factor codebook S4 (signed, 4-bit two's-complement values)

Symbols: 16. Values per symbol: 1. Bits per value: 4. Longest code length: 8.

```
  0: 1 001 0100 01110 01111 0101100 01011010 01011101
  8: - 01011100 01011011 0101111 010101 010100 0110 000
```

#### Scale-factor codebook S5 (signed, 5-bit two's-complement values)

Symbols: 32. Values per symbol: 1. Bits per value: 5. Longest code length: 8.

```
  0: 000 101 0111 1100 0100 0010 0011 0101
  8: 1001 10000 100011 0110011 0110110 1101110 01100000 01100101
 16: 01100010 01100001 01100011 01100100 1101111 1101101 1101100 1101011
 24: 1101010 1101000 1101001 1000101 1000100 0110111 011010 111
```

#### Spectrum codebook set 0, coded precision 2, group 0

Symbols: 16. Values per symbol: 2. Bits per value: 2. Longest code length: 3.

```
  0: - 000 - 001 011 111 - 100
  8: - - - - 010 101 - 110
```

#### Spectrum codebook set 0, coded precision 2, group 1

Symbols: 256. Values per symbol: 4. Bits per value: 2. Longest code length: 8.

```
  0: - 0010 - 0011 10000 111100 - 111111
  8: - - - - 10001 111110 - 111101
 16: 01110 000000 - 111001 011000 0100110 - 1110101
 24: - - - - 011011 0100100 - 1101101
 32: - - - - - - - -
 40: - - - - - - - -
 48: 01111 111000 - 000001 011010 1101100 - 0100101
 56: - - - - 011001 1110100 - 0100111
 64: 10110 010100 - 010111 1110110 0000110 - 0001001
 72: - - - - 110101 1100100 - 1101111
 80: 100110 0000100 - 1100011 0100010 10100010 - 10010111
 88: - - - - 1100111 10100000 - 0001101
 96: - - - - - - - -
104: - - - - - - - -
112: 101011 1010010 - 0001011 0100000 10010010 - 10010001
120: - - - - 1100001 0001110 - 10010101
128: - - - - - - - -
136: - - - - - - - -
144: - - - - - - - -
152: - - - - - - - -
160: - - - - - - - -
168: - - - - - - - -
176: - - - - - - - -
184: - - - - - - - -
192: 10111 010110 - 010101 110100 1101110 - 1100101
200: - - - - 1110111 0001000 - 0000111
208: 101010 0001010 - 1010011 1100000 10010100 - 0001111
216: - - - - 0100001 10010000 - 10010011
224: - - - - - - - -
232: - - - - - - - -
240: 100111 1100010 - 0000101 1100110 0001100 - 10100001
248: - - - - 0100011 10010110 - 10100011
```

#### Spectrum codebook set 0, coded precision 2, group 2

Symbols: 256. Values per symbol: 4. Bits per value: 2. Longest code length: 9.

```
  0: 110 0010 - 0011 10110 011110 - 100001
  8: - - - - 10111 100000 - 011111
 16: 11100 1010100 - 100111 010000 10100110 - 0100111
 24: - - - - 010101 10100100 - 0101101
 32: - - - - - - - -
 40: - - - - - - - -
 48: 11101 100110 - 1010101 010100 0101100 - 10100101
 56: - - - - 010001 0100110 - 10100111
 64: 11110 000000 - 000011 1001010 01110100 - 01110001
 72: - - - - 100011 0001010 - 0001001
 80: 011000 01110010 - 0001101 10100010 101011010 - 100100011
 88: - - - - 0001111 101011000 - 01011101
 96: - - - - - - - -
104: - - - - - - - -
112: 011011 10101110 - 01110111 10010010 101000000 - 100100001
120: - - - - 0100101 01011110 - 101000011
128: - - - - - - - -
136: - - - - - - - -
144: - - - - - - - -
152: - - - - - - - -
160: - - - - - - - -
168: - - - - - - - -
176: - - - - - - - -
184: - - - - - - - -
192: 11111 000010 - 000001 100010 0001000 - 0001011
200: - - - - 1001011 01110000 - 01110101
208: 011010 01110110 - 10101111 0100100 101000010 - 01011111
216: - - - - 10010011 100100000 - 101000001
224: - - - - - - - -
232: - - - - - - - -
240: 011001 0001100 - 01110011 0001110 01011100 - 101011001
248: - - - - 10100011 100100010 - 101011011
```

#### Spectrum codebook set 0, coded precision 2, group 3

Symbols: 256. Values per symbol: 4. Bits per value: 2. Longest code length: 10.

```
  0: 10 0010 - 0011 11110 010000 - 010011
  8: - - - - 11111 010010 - 010001
 16: 11010 0110000 - 011011 000000 01100100 - 11000001
 24: - - - - 000011 01010010 - 01111101
 32: - - - - - - - -
 40: - - - - - - - -
 48: 11011 011010 - 0110001 000010 01111100 - 01010011
 56: - - - - 000001 11000000 - 01100101
 64: 11100 1100010 - 1100101 0101010 110011000 - 110011011
 72: - - - - 010111 01111000 - 01111011
 80: 000100 011111110 - 01110111 01010000 1100111010 - 0111111001
 88: - - - - 01110011 1100111000 - 011100001
 96: - - - - - - - -
104: - - - - - - - -
112: 000111 01100110 - 110000111 110011110 1100001000 - 1100001011
120: - - - - 01110101 011100010 - 0111111011
128: - - - - - - - -
136: - - - - - - - -
144: - - - - - - - -
152: - - - - - - - -
160: - - - - - - - -
168: - - - - - - - -
176: - - - - - - - -
184: - - - - - - - -
192: 11101 1100100 - 1100011 010110 01111010 - 01111001
200: - - - - 0101011 110011010 - 110011001
208: 000110 110000110 - 01100111 01110100 0111111010 - 011100011
216: - - - - 110011111 1100001010 - 1100001001
224: - - - - - - - -
232: - - - - - - - -
240: 000101 01110110 - 011111111 01110010 011100000 - 1100111001
248: - - - - 01010001 0111111000 - 1100111011
```

#### Spectrum codebook set 0, coded precision 3, group 0

Symbols: 64. Values per symbol: 2. Bits per value: 3. Longest code length: 7.

```
  0: - - 0010 11000 - 11001 0011 -
  8: - - 10010 00010 - 01001 10101 -
 16: 11010 01010 111110 101100 - 101111 00001 01101
 24: 01110 111000 100000 1111000 - 1111011 100011 111011
 32: - - - - - - - -
 40: 01111 111010 100010 1111010 - 1111001 100001 111001
 48: 11011 01100 00000 101110 - 101101 111111 01011
 56: - - 10100 01000 - 00011 10011 -
```

#### Spectrum codebook set 0, coded precision 3, group 1

Symbols: 64. Values per symbol: 2. Bits per value: 3. Longest code length: 7.

```
  0: 1101 11000 10110 111010 - 111011 10111 11001
  8: 10010 111110 01000 011100 - 011011 00111 00001
 16: 10000 00010 101000 1111000 - 1111011 011111 00101
 24: 101010 010110 1110010 0101010 - 0101001 1110001 011001
 32: - - - - - - - -
 40: 101011 011000 1110000 0101000 - 0101011 1110011 010111
 48: 10001 00100 011110 1111010 - 1111001 101001 00011
 56: 10011 00000 00110 011010 - 011101 01001 111111
```

#### Spectrum codebook set 0, coded precision 3, group 2

Symbols: 64. Values per symbol: 2. Bits per value: 3. Longest code length: 8.

```
  0: 101 0110 10000 001000 - 001001 10001 0111
  8: 0100 10010 111110 1101010 - 1101101 111101 11001
 16: 00110 111010 000110 0000010 - 0000001 000101 111001
 24: 000010 0010110 11011100 00101010 - 00101001 11011111 1101001
 32: - - - - - - - -
 40: 000011 1101000 11011110 00101000 - 00101011 11011101 0010111
 48: 00111 111000 000100 0000000 - 0000011 000111 111011
 56: 0101 11000 111100 1101100 - 1101011 111111 10011
```

#### Spectrum codebook set 0, coded precision 3, group 3

Symbols: 64. Values per symbol: 2. Bits per value: 3. Longest code length: 10.

```
  0: 00 1010 01010 0110100 - 0110101 01011 1011
  8: 1000 11100 110010 11011010 - 11011101 110101 11111
 16: 01000 011110 0111010 01101100 - 01100011 0111001 110001
 24: 0110010 01101110 01100000 1101111010 - 1101111001 110111111 11011001
 32: - - - - - - - -
 40: 0110011 11011000 110111110 1101111000 - 1101111011 01100001 01101111
 48: 01001 110000 0111000 01100010 - 01101101 0111011 011111
 56: 1001 11110 110100 11011100 - 11011011 110011 11101
```

#### Spectrum codebook set 0, coded precision 4, group 0

Symbols: 256. Values per symbol: 2. Bits per value: 4. Longest code length: 9.

```
  0: - - - - 011000 001110 1011110 0101000
  8: - 0101001 1011111 001111 011001 - - -
 16: - - - - 1110110 1101110 0111110 0000100
 24: - 0010111 1000101 1111011 010011 - - -
 32: - - - - 1001010 1001000 0010000 11001110
 40: - 11100001 0100011 1010101 1010011 - - -
 48: - - - - 0001000 0011000 11010110 10011110
 56: - 10011101 11100101 0101011 0011011 - - -
 64: 1111100 1011100 0111000 11111100 0000010 11010010 10011010 01011100
 72: - 01101011 10100011 11011001 0001111 11111111 0111101 1100001
 80: 1110100 1010110 0110110 0000000 11001100 10001100 01011000 111100010
 88: - 00001111 01011111 10100001 11010101 0001101 0111011 1011001
 96: 1000000 0010100 11011010 10110110 10000100 01000000 111100000 110010110
104: - 110100001 00001101 01000011 10000111 11000111 11100011 0001011
112: 11110010 11000100 10001110 01011010 00100100 111001100 110010100 101101000
120: - 101101011 110100011 111001111 00100111 01101001 10011001 11001001
128: - - - - - - - -
136: - - - - - - - -
144: 11110011 11001000 10011000 01101000 00100110 111001110 110100010 101101010
152: - 101101001 110010101 111001101 00100101 01011011 10001111 11000101
160: 1000001 0001010 11100010 11000110 10000110 01000010 00001100 110100000
168: - 110010111 111100001 01000001 10000101 10110111 11011011 0010101
176: 1110101 1011000 0111010 0001100 11010100 10100000 01011110 00001110
184: - 111100011 01011001 10001101 11001101 0000001 0110111 1010111
192: 1111101 1100000 0111100 11111110 0001110 11011000 10100010 01101010
200: - 01011101 10011011 11010011 0000011 11111101 0111001 1011101
208: - - - - 0011010 0101010 11100100 10011100
216: - 10011111 11010111 0011001 0001001 - - -
224: - - - - 1010010 1010100 0100010 11100000
232: - 11001111 0010001 1001001 1001011 - - -
240: - - - - 010010 1111010 1000100 0010110
248: - 0000101 0111111 1101111 1110111 - - -
```

#### Spectrum codebook set 0, coded precision 4, group 1

Symbols: 256. Values per symbol: 2. Bits per value: 4. Longest code length: 10.

```
  0: 00011 011000 1011000 0000000 1100110 0111100 11010110 01111100
  8: - 01111101 11010111 0111101 1100111 0000001 1011001 011001
 16: 000010 1100100 0110110 11011010 1001100 0011100 10111110 00101100
 24: - 00110111 11000101 0101001 1001011 11100111 0111011 1101001
 32: 1000100 0101110 11111010 10010010 0100000 11111000 10000110 111111100
 40: - 111100111 01111111 11110101 0100011 10101101 11111101 0101101
 48: 11110110 11011100 10011100 00111110 11110000 10110110 00100110 110000110
 56: - 110001101 00101111 10110101 11100001 00111101 10101111 11011001
 64: 1010100 1000000 0010100 11101100 10111100 01010100 111000110 100001000
 72: - 100001011 111000101 01101001 10111001 11011111 0011001 1000111
 80: 0100110 0001000 11100100 10100010 01010110 111011100 101000010 001101010
 88: - 010010001 100100011 111011111 01001011 10100111 11101011 0001011
 96: 11000000 10011110 01101010 00100010 110101010 101000000 010010010 1111001010
104: - 1110100111 001001011 100100001 110001111 00000111 01110001 10100101
112: 00100000 00000100 110101000 101110100 011100100 001101000 1110100100 1011101110
120: - 1011101101 1111001001 001001001 011100111 110000101 111010001 111111111
128: - - - - - - - -
136: - - - - - - - -
144: 00100001 111111110 111010000 110000100 011100110 001001000 1111001000 1011101100
152: - 1011101111 1110100101 001101001 011100101 101110101 110101001 00000101
160: 11000001 10100100 01110000 00000110 110001110 100100000 001001010 1110100110
168: - 1111001011 010010011 101000001 110101011 00100011 01101011 10011111
176: 0100111 0001010 11101010 10100110 01001010 111011110 100100010 010010000
184: - 001101011 101000011 111011101 01010111 10100011 11100101 0001001
192: 1010101 1000110 0011000 11011110 10111000 01101000 111000100 100001010
200: - 100001001 111000111 01010101 10111101 11101101 0010101 1000001
208: 11110111 11011000 10101110 00111100 11100000 10110100 00101110 110001100
216: - 110000111 00100111 10110111 11110001 00111111 10011101 11011101
224: 1000101 0101100 11111100 10101100 0100010 11110100 01111110 111100110
232: - 111111101 10000111 11111001 0100001 10010011 11111011 0101111
240: 000011 1101000 0111010 11100110 1001010 0101000 11000100 00110110
248: - 00101101 10111111 0011101 1001101 11011011 0110111 1100101
```

#### Spectrum codebook set 0, coded precision 4, group 2

Symbols: 256. Values per symbol: 2. Bits per value: 4. Longest code length: 10.

```
  0: 0010 111110 010110 1100000 1001110 11011100 01001010 100110000
  8: - 100110001 01001011 11011101 1001111 1100001 010111 111111
 16: 00010 101100 1110110 1000010 0110100 11001110 00000010 011101000
 24: - 011001111 00000001 11010001 0110111 1000101 1111011 101111
 32: 010100 1110010 1010010 0011010 11100000 10000000 110011000 000011110
 40: - 000011101 110011011 10000011 11011111 0011001 1010101 1111001
 48: 1010000 0111100 0000100 11000100 10010110 00001100 011101010 1101001010
 56: - 1101001111 011101101 111010111 10010101 10101111 0000011 0111111
 64: 1000110 0100110 11010110 10010010 01000110 101011010 1110101000 0100001000
 72: - 0100001111 1110100011 100110101 00111001 10010001 11011001 0110001
 80: 11010100 11001010 01110010 111000110 100110110 010010000 1010110010 0100000100
 88: - 0100000011 0100010001 010001011 100110011 111010011 01110001 11001001
 96: 00111110 110110100 110001100 011001100 1110001010 1010110000 0100000110 0011110010
104: - 0011101111 0100000001 0100010011 1110100001 011001011 110001111 110110111
112: 011101110 010010010 1110001000 1101001000 0100001010 0011110100 0011110000 0011101010
120: - 0011101001 0011101101 0011110111 0100001101 1101001101 1110101011 011001001
128: - - - - - - - -
136: - - - - - - - -
144: 011101111 011001000 1110101010 1101001100 0100001100 0011110110 0011101100 0011101000
152: - 0011101011 0011110001 0011110101 0100001011 1101001001 1110001001 010010011
160: 00111111 110110110 110001110 011001010 1110100000 0100010010 0100000000 0011101110
168: - 0011110011 0100000111 1010110001 1110001011 011001101 110001101 110110101
176: 11010101 11001000 01110000 111010010 100110010 010001010 0100010000 0100000010
184: - 0100000101 1010110011 010010001 100110111 111000111 01110011 11001011
192: 1000111 0110000 11011000 10010000 00111000 100110100 1110100010 0100001110
200: - 0100001001 1110101001 101011011 01000111 10010011 11010111 0100111
208: 1010001 0111110 0000010 10101110 10010100 111010110 011101100 1101001110
216: - 1101001011 011101011 00001101 10010111 11000101 0000101 0111101
224: 010101 1111000 1010100 0011000 11011110 10000010 110011010 000011100
232: - 000011111 110011001 10000001 11100001 0011011 1010011 1110011
240: 00011 101110 1111010 1000100 0110110 11010000 00000000 011001110
248: - 011101001 00000011 11001111 0110101 1000011 1110111 101101
```

#### Spectrum codebook set 0, coded precision 4, group 3

Symbols: 256. Values per symbol: 2. Bits per value: 4. Longest code length: 10.

```
  0: 1010 10010 110000 1101110 0100100 01110100 011101100 0001111110
  8: - 0001111111 011101101 01110101 0100101 1101111 110001 10011
 16: 10000 111100 011000 1011010 0000010 01000110 010011110 0001111100
 24: - 0001111001 011100101 01001101 0000111 1100101 011011 111111
 32: 101110 010110 1110010 0011010 11010110 111000110 1110110100 0001100110
 40: - 0001101011 1110110111 111011001 11010101 0100001 1110101 010101
 48: 1101100 0111110 0011110 11001100 01000100 011110010 0010000010 0001011100
 56: - 0001011111 0010000111 011110101 00110001 11001111 0010111 1011001
 64: 0011100 11101110 11010000 00100100 111000000 0010001110 0001101110 0001001000
 72: - 0001001101 0001101101 0010001001 011110111 00110011 11010011 0000001
 80: 01110000 00101000 111000010 011110000 0010001010 0001110100 0001010100 0001000000
 88: - 0001000011 0001010011 0001110011 0010011001 011101111 111000101 00101011
 96: 011100110 001001110 0010001100 0010000000 0001101000 0001011000 0001000110 0000101010
104: - 0000101001 0001000101 0001010001 0001100101 0010000101 0010011011 010011101
112: 0001111010 0001110110 0001100000 0001010110 0001001110 0000101100 0000100100 0000100010
120: - 0000100001 0000100111 0000101111 0001001011 0001011011 0001100011 0001110001
128: - - - - - - - -
136: - - - - - - - -
144: 0001111011 0001110000 0001100010 0001011010 0001001010 0000101110 0000100110 0000100000
152: - 0000100011 0000100101 0000101101 0001001111 0001010111 0001100001 0001110111
160: 011100111 010011100 0010011010 0010000100 0001100100 0001010000 0001000100 0000101000
168: - 0000101011 0001000111 0001011001 0001101001 0010000001 0010001101 001001111
176: 01110001 00101010 111000100 011101110 0010011000 0001110010 0001010010 0001000010
184: - 0001000001 0001010101 0001110101 0010001011 011110001 111000011 00101001
192: 0011101 0000000 11010010 00110010 011110110 0010001000 0001101100 0001001100
200: - 0001001001 0001101111 0010001111 111000001 00100101 11010001 11101111
208: 1101101 1011000 0010110 11001110 00110000 011110100 0010000110 0001011110
216: - 0001011101 0010000011 011110011 01000101 11001101 0011111 0111111
224: 101111 010100 1110100 0100000 11010100 111011000 1110110110 0001101010
232: - 0001100111 1110110101 111000111 11010111 0011011 1110011 010111
240: 10001 111110 011010 1100100 0000110 01001100 011100100 0001111000
248: - 0001111101 010011111 01000111 0000011 1011011 011001 111101
```

#### Spectrum codebook set 0, coded precision 5, group 0

Symbols: 32. Values per symbol: 1. Bits per value: 5. Longest code length: 6.

```
  0: 11001 10110 10010 01110 00110 111010 111000 110000
  8: 0000 0100 11110 11010 10100 10000 01100 00100
 16: - 00101 01101 10001 10101 11011 11111 0101
 24: 0001 110001 111001 111011 00111 01111 10011 10111
```

#### Spectrum codebook set 0, coded precision 5, group 1

Symbols: 32. Values per symbol: 1. Bits per value: 5. Longest code length: 6.

```
  0: 1001 0100 0000 11110 11010 10100 01100 00110
  8: 11000 10110 01110 00100 111010 111000 100010 100000
 16: - 100001 100011 111001 111011 00101 01111 10111
 24: 11001 00111 01101 10101 11011 11111 0001 0101
```

#### Spectrum codebook set 0, coded precision 5, group 2

Symbols: 32. Values per symbol: 1. Bits per value: 5. Longest code length: 7.

```
  0: 000 1100 1000 0100 11110 10110 10100 00110
  8: 01100 00100 111000 011110 1110110 1110100 0111010 0111000
 16: - 0111001 0111011 1110101 1110111 011111 111001 00101
 24: 01101 00111 10101 10111 11111 0101 1001 1101
```

#### Spectrum codebook set 0, coded precision 5, group 3

Symbols: 32. Values per symbol: 1. Bits per value: 5. Longest code length: 8.

```
  0: 010 1110 1010 1000 0010 11010 01110 00010
  8: 00000 110000 011000 1100110 0110110 0110100 11001010 11001000
 16: - 11001001 11001011 0110101 0110111 1100111 011001 110001
 24: 00001 00011 01111 11011 0011 1001 1011 1111
```

#### Spectrum codebook set 0, coded precision 6, group 0

Symbols: 64. Values per symbol: 1. Bits per value: 6. Longest code length: 7.

```
  0: 110101 110000 101010 101000 100100 100000 011000 001110
  8: 001100 1111110 1111100 1110010 1110000 1101000 1011110 1011100
 16: 00100 01110 01000 00000 111100 111010 110110 110010
 24: 101100 100110 100010 011010 010110 010100 000110 000100
 32: - 000101 000111 010101 010111 011011 100011 100111
 40: 101101 110011 110111 111011 111101 00001 01001 01111
 48: 00101 1011101 1011111 1101001 1110001 1110011 1111101 1111111
 56: 001101 001111 011001 100001 100101 101001 101011 110001
```

#### Spectrum codebook set 0, coded precision 6, group 1

Symbols: 64. Values per symbol: 1. Bits per value: 6. Longest code length: 7.

```
  0: 10100 01110 01000 00100 00010 111110 111100 111000
  8: 110100 110000 101010 100100 011010 011000 001110 000010
 16: 110010 110110 101100 100110 100000 010110 001100 000000
 24: 1110110 1110100 1011110 1011100 1000110 1000100 0101010 0101000
 32: - 0101001 0101011 1000101 1000111 1011101 1011111 1110101
 40: 1110111 000001 001101 010111 100001 100111 101101 110111
 48: 110011 000011 001111 011001 011011 100101 101011 110001
 56: 110101 111001 111101 111111 00011 00101 01001 01111
```

#### Spectrum codebook set 0, coded precision 6, group 2

Symbols: 64. Values per symbol: 1. Bits per value: 6. Longest code length: 8.

```
  0: 0000 11100 11000 10100 10000 01010 01000 00010
  8: 111110 110110 101110 101100 100100 011100 001110 001000
 16: 011110 011010 001100 1111010 1101010 1101000 1001100 0110010
 24: 0010110 0010100 11110010 11110000 10011110 10011100 01100010 01100000
 32: - 01100001 01100011 10011101 10011111 11110001 11110011 0010101
 40: 0010111 0110011 1001101 1101001 1101011 1111011 001101 011011
 48: 011111 001001 001111 011101 100101 101101 101111 110111
 56: 111111 00011 01001 01011 10001 10101 11001 11101
```

#### Spectrum codebook set 0, coded precision 6, group 3

Symbols: 64. Values per symbol: 1. Bits per value: 6. Longest code length: 9.

```
  0: 0110 0010 11100 11010 10110 10010 01110 01010
  8: 00010 111110 110010 101010 100010 100000 010000 1111010
 16: 000000 1111000 1100000 1010000 0100100 0000110 11000110 11000100
 24: 10100100 01001110 00001010 00001000 101001110 101001100 010011010 010011000
 32: - 010011001 010011011 101001101 101001111 00001001 00001011 01001111
 40: 10100101 11000101 11000111 0000111 0100101 1010001 1100001 1111001
 48: 000001 1111011 010001 100001 100011 101011 110011 111111
 56: 00011 01011 01111 10011 10111 11011 11101 0011
```

#### Spectrum codebook set 0, coded precision 7, group 0

Symbols: 128. Values per symbol: 1. Bits per value: 7. Longest code length: 8.

```
  0: 1101100 1100110 1100010 1011100 1010110 1010000 1010010 1001110
  8: 1001000 0111110 0110110 0110100 0101010 0100110 0011110 0010110
 16: 0001110 0001000 0000000 11110110 11110100 11101110 11101100 11100010
 24: 11100000 11011010 11010010 11010000 10111110 10111100 10110010 10110000
 32: 001100 100000 011100 010110 010000 001000 000010 1111110
 40: 1111100 1111000 1110100 1110010 1101110 1101010 1100100 1100000
 48: 1011010 1010100 1001100 1001010 1000110 1000100 0111100 0110010
 56: 0110000 0101000 0100100 0011100 0010100 0001100 0001010 0000010
 64: - 0000011 0001011 0001101 0010101 0011101 0100101 0101001
 72: 0110001 0110011 0111101 1000101 1000111 1001011 1001101 1010101
 80: 1011011 1100001 1100101 1101011 1101111 1110011 1110101 1111001
 88: 1111101 1111111 000011 001001 010001 010111 011101 100001
 96: 001101 10110001 10110011 10111101 10111111 11010001 11010011 11011011
104: 11100001 11100011 11101101 11101111 11110101 11110111 0000001 0001001
112: 0001111 0010111 0011111 0100111 0101011 0110101 0110111 0111111
120: 1001001 1001111 1010011 1010001 1010111 1011101 1100011 1100111
```

#### Spectrum codebook set 0, coded precision 7, group 1

Symbols: 128. Values per symbol: 1. Bits per value: 7. Longest code length: 8.

```
  0: 101010 100100 011100 011000 010010 001110 001010 000110
  8: 000010 1111110 1111100 1111010 1110110 1110010 1110000 1101010
 16: 1101000 1100010 1011100 1011010 1010010 1001110 1000110 1000010
 24: 0111100 0110100 0101010 0101000 0100000 0010010 0010000 0001000
 32: 1100110 1110100 1101100 1100100 1011110 1011000 1010000 1000100
 40: 1000000 0110110 0101100 0100010 0011010 0001010 0000010 0000000
 48: 11110010 11110000 11011110 11011100 11000010 11000000 10101110 10101100
 56: 10011010 10011000 01111110 01111100 01011110 01011100 00110010 00110000
 64: - 00110001 00110011 01011101 01011111 01111101 01111111 10011001
 72: 10011011 10101101 10101111 11000001 11000011 11011101 11011111 11110001
 80: 11110011 0000001 0000011 0001011 0011011 0100011 0101101 0110111
 88: 1000001 1000101 1010001 1011001 1011111 1100101 1101101 1110101
 96: 1100111 0001001 0010001 0010011 0100001 0101001 0101011 0110101
104: 0111101 1000011 1000111 1001111 1010011 1011011 1011101 1100011
112: 1101001 1101011 1110001 1110011 1110111 1111011 1111101 1111111
120: 000011 000111 001011 001111 010011 011001 011101 100101
```

#### Spectrum codebook set 0, coded precision 7, group 2

Symbols: 128. Values per symbol: 1. Bits per value: 7. Longest code length: 9.

```
  0: 00011 111110 111000 110100 110000 101100 101000 100100
  8: 100000 011100 010110 010100 001110 001010 000100 000000
 16: 1111010 1110110 1101110 1101100 1100100 1011110 1010110 1001110
 24: 1001100 1000100 0110110 0110000 0100010 0011000 0010010 0000100
 32: 0111100 0111110 0110010 0100100 0100000 0010000 11110010 11110000
 40: 11101000 11001110 10111010 10111000 10101000 10001100 01101010 01001110
 48: 01001100 00110100 00001110 00001100 111010110 111010100 110011010 110011000
 56: 101010110 101010100 100011110 100011100 011010010 011010000 001101110 001101100
 64: - 001101101 001101111 011010001 011010011 100011101 100011111 101010101
 72: 101010111 110011001 110011011 111010101 111010111 00001101 00001111 00110101
 80: 01001101 01001111 01101011 10001101 10101001 10111001 10111011 11001111
 88: 11101001 11110001 11110011 0010001 0100001 0100101 0110011 0111111
 96: 0111101 0000101 0010011 0011001 0100011 0110001 0110111 1000101
104: 1001101 1001111 1010111 1011111 1100101 1101101 1101111 1110111
112: 1111011 000001 000101 001011 001111 010101 010111 011101
120: 100001 100101 101001 101101 110001 110101 111001 111111
```

#### Spectrum codebook set 0, coded precision 7, group 3

Symbols: 128. Values per symbol: 1. Bits per value: 7. Longest code length: 10.

```
  0: 01101 01010 00100 00000 111010 110110 110010 110000
  8: 101100 101000 100110 100010 011110 011000 010010 001110
 16: 000110 1111110 1111010 1110000 1101010 1011110 1010110 1010100
 24: 1001000 1000000 0111000 0100010 0011010 0001010 11111000 11100110
 32: 0001000 11111010 11110000 11010010 10111010 10111000 10010100 10000100
 40: 01110100 01000010 00110010 111100110 111001010 111001000 110100010 100101110
 48: 100001110 100001100 011101100 010000010 001100010 001100000 1111001010 1111001000
 56: 1101000010 1101000000 1001011010 1001011000 0111011110 0111011100 0100000010 0100000000
 64: - 0100000001 0100000011 0111011101 0111011111 1001011001 1001011011 1101000001
 72: 1101000011 1111001001 1111001011 001100001 001100011 010000011 011101101 100001101
 80: 100001111 100101111 110100011 111001001 111001011 111100111 00110011 01000011
 88: 01110101 10000101 10010101 10111001 10111011 11010011 11110001 11111011
 96: 0001001 11100111 11111001 0001011 0011011 0100011 0111001 1000001
104: 1001001 1010101 1010111 1011111 1101011 1110001 1111011 1111111
112: 000111 001111 010011 011001 011111 100011 100111 101001
120: 101101 110001 110011 110111 111011 00001 00101 01011
```

#### Spectrum codebook set 1, coded precision 2, group 1

Symbols: 256. Values per symbol: 4. Bits per value: 2. Longest code length: 10.

```
  0: - 1110 - 1111 1000 00110 - 01011
  8: - - - - 1001 01010 - 00111
 16: 0110 0001010 - 101001 000110 101011000 - 0100011
 24: - - - - 010011 101110100 - 0100001
 32: - - - - - - - -
 40: - - - - - - - -
 48: 0111 101000 - 0001011 010010 0100000 - 101110101
 56: - - - - 000111 0100010 - 101011001
 64: 1100 10111100 - 10111111 00100010 1010111000 - 1010111011
 72: - - - - 001011 101110000 - 101011011
 80: 00000 0001001110 - 101011111 001000010 0001001010 - 0001000001
 88: - - - - 1010101 0001000100 - 0001001101
 96: - - - - - - - -
104: - - - - - - - -
112: 101101 101110010 - 1011101101 001000000 0001000010 - 0001000111
120: - - - - 0010011 1011101110 - 0001001001
128: - - - - - - - -
136: - - - - - - - -
144: - - - - - - - -
152: - - - - - - - -
160: - - - - - - - -
168: - - - - - - - -
176: - - - - - - - -
184: - - - - - - - -
192: 1101 10111110 - 10111101 001010 101011010 - 101110001
200: - - - - 00100011 1010111010 - 1010111001
208: 101100 1011101100 - 101110011 0010010 0001001000 - 1011101111
216: - - - - 001000001 0001000110 - 0001000011
224: - - - - - - - -
232: - - - - - - - -
240: 00001 101011110 - 0001001111 1010100 0001001100 - 0001000101
248: - - - - 001000011 0001000000 - 0001001011
```

#### Spectrum codebook set 1, coded precision 2, group 2

Symbols: 256. Values per symbol: 4. Bits per value: 2. Longest code length: 10.

```
  0: 11 1000 - 1001 0010 011000 - 011011
  8: - - - - 0011 011010 - 011001
 16: 0000 101111100 - 1010101 1010110 011101000 - 01111101
 24: - - - - 1011001 011110110 - 01111111
 32: - - - - - - - -
 40: - - - - - - - -
 48: 0001 1010100 - 101111101 1011000 01111110 - 011110111
 56: - - - - 1010111 01111100 - 011101001
 64: 0100 10100010 - 10100001 101111010 0111011010 - 0111011001
 72: - - - - 1010011 0111101000 - 1011110011
 80: 1011100 0111010110 - 0111100111 0111101010 0111100010 - 0111001111
 88: - - - - 101111111 0111001010 - 0111011101
 96: - - - - - - - -
104: - - - - - - - -
112: 1011011 1011110000 - 0111011111 0111100100 0111001100 - 0111010101
120: - - - - 01110001 0111100000 - 0111001001
128: - - - - - - - -
136: - - - - - - - -
144: - - - - - - - -
152: - - - - - - - -
160: - - - - - - - -
168: - - - - - - - -
176: - - - - - - - -
184: - - - - - - - -
192: 0101 10100000 - 10100011 1010010 1011110010 - 0111101001
200: - - - - 101111011 0111011000 - 0111011011
208: 1011010 0111011110 - 1011110001 01110000 0111001000 - 0111100001
216: - - - - 0111100101 0111010100 - 0111001101
224: - - - - - - - -
232: - - - - - - - -
240: 1011101 0111100110 - 0111010111 101111110 0111011100 - 0111001011
248: - - - - 0111101011 0111001110 - 0111100011
```

#### Spectrum codebook set 1, coded precision 2, group 3

Symbols: 256. Values per symbol: 4. Bits per value: 2. Longest code length: 10.

```
  0: 1 0000 - 0001 01010 0011100 - 0110011
  8: - - - - 01011 0110010 - 0011101
 16: 01000 011011000 - 0110001 01101110 0011111010 - 011010111
 24: - - - - 0010001 0011110100 - 011010101
 32: - - - - - - - -
 40: - - - - - - - -
 48: 01001 0110000 - 011011001 0010000 011010100 - 0011110101
 56: - - - - 01101111 011010110 - 0011111011
 64: 01110 011011010 - 00100101 011010010 0011010100 - 0011011011
 72: - - - - 0010111 0011111110 - 0011111101
 80: 0010100 0011011100 - 0011111001 0011110010 0011010110 - 0010011011
 88: - - - - 0110100011 0010011100 - 0011010011
 96: - - - - - - - -
104: - - - - - - - -
112: 0011001 0011110110 - 0011011001 0011110000 0010011110 - 0011010001
120: - - - - 0110100001 0011011110 - 0010011001
128: - - - - - - - -
136: - - - - - - - -
144: - - - - - - - -
152: - - - - - - - -
160: - - - - - - - -
168: - - - - - - - -
176: - - - - - - - -
184: - - - - - - - -
192: 01111 00100100 - 011011011 0010110 0011111100 - 0011111111
200: - - - - 011010011 0011011010 - 0011010101
208: 0011000 0011011000 - 0011110111 0110100000 0010011000 - 0011011111
216: - - - - 0011110001 0011010000 - 0010011111
224: - - - - - - - -
232: - - - - - - - -
240: 0010101 0011111000 - 0011011101 0110100010 0011010010 - 0010011101
248: - - - - 0011110011 0010011010 - 0011010111
```

#### Spectrum codebook set 1, coded precision 3, group 1

Symbols: 64. Values per symbol: 2. Bits per value: 3. Longest code length: 9.

```
  0: 01 0010 11110 101010 - 101011 11111 0011
  8: 10110 100000 111010 1100100 - 000101 00001 100011
 16: 11010 100110 1110000 0001100 - 11001111 1110011 110001
 24: 100100 0001110 11001100 101000110 - 101000101 10100001 1010011
 32: - - - - - - - -
 40: 100101 1010010 10100000 101000100 - 101000111 11001101 0001111
 48: 11011 110000 1110010 11001110 - 0001101 1110001 100111
 56: 10111 100010 00000 000100 - 1100101 111011 100001
```

#### Spectrum codebook set 1, coded precision 3, group 2

Symbols: 64. Values per symbol: 2. Bits per value: 3. Longest code length: 10.

```
  0: 11 1000 10100 1011110 - 1011111 10101 1001
  8: 0100 00010 011100 10111010 - 0010001 011111 00001
 16: 01100 001100 0010100 101100110 - 00101101 0010011 001111
 24: 1011010 10110000 001011110 0010111000 - 0010111011 101100101 10111001
 32: - - - - - - - -
 40: 1011011 10111000 101100100 0010111010 - 0010111001 001011111 10110001
 48: 01101 001110 0010010 00101100 - 101100111 0010101 001101
 56: 0101 00000 011110 0010000 - 10111011 011101 00011
```

#### Spectrum codebook set 1, coded precision 3, group 3

Symbols: 64. Values per symbol: 2. Bits per value: 3. Longest code length: 10.

```
  0: 0 1010 111000 11101110 - 11101111 111001 1011
  8: 1000 111100 1101110 111011000 - 11000001 1110101 111111
 16: 110010 1101000 11000100 1101011000 - 1100001111 11000111 1101101
 24: 11010100 110101110 1100001100 1100001000 - 1100001011 1101011011 111011011
 32: - - - - - - - -
 40: 11010101 111011010 1101011010 1100001010 - 1100001001 1100001101 110101111
 48: 110011 1101100 11000110 1100001110 - 1101011001 11000101 1101001
 56: 1001 111110 1110100 11000000 - 111011001 1101111 111101
```

#### Spectrum codebook set 1, coded precision 4, group 1

Symbols: 256. Values per symbol: 2. Bits per value: 4. Longest code length: 10.

```
  0: 1110 11000 010000 11110000 100100 1011010 11110110 01111000
  8: - 01111001 11110111 1011011 100101 11110001 010001 11001
 16: 01100 010100 0011100 00110110 1011100 0010010 10011110 111100100
 24: - 00001011 10101001 0111011 1011111 01110001 0011001 010111
 32: 1101110 0000000 00111110 100010100 0000010 10110000 110101010 001111010
 40: - 010011001 111100111 10110011 0001011 100110001 01111111 0001101
 48: 11011000 111111110 100010010 1000101110 10000110 00010000 100110100 1101011100
 56: - 1101011111 100110011 00010011 10000001 1000101101 100011001 01111011
 64: 001010 1010000 11111000 01001110 110110100 101010100 1111101100 0011010010
 72: - 0011010111 1111010111 100110111 111111101 01110011 11111101 1010111
 80: 1010010 0010000 10001110 111101000 100011010 1111101110 0011110010 0000111100
 88: - 0000111111 0011110001 1111010101 100010001 111110101 10011101 0100101
 96: 11010010 10000010 110100000 011111000 1101101110 0011010100 0001110010 0000111010
104: - 0000100111 0001110001 0001111101 1101101101 011111011 110101101 10000101
112: 00001100 110101000 000111100 1101000110 0011010000 0001110110 0000100100 0000100000
120: - 0000100011 0000111001 0001110101 0001111111 1101000101 010011011 101010111
128: - - - - - - - -
136: - - - - - - - -
144: 00001101 101010110 010011010 1101000100 0001111110 0001110100 0000111000 0000100010
152: - 0000100001 0000100101 0001110111 0011010001 1101000111 000111101 110101001
160: 11010011 10000100 110101100 011111010 1101101100 0001111100 0001110000 0000100110
168: - 0000111011 0001110011 0011010101 1101101111 011111001 110100001 10000011
176: 1010011 0100100 10011100 111110100 100010000 1111010100 0011110000 0000111110
184: - 0000111101 0011110011 1111101111 100011011 111101001 10001111 0010001
192: 001011 1010110 11111100 01110010 111111100 100110110 1111010110 0011010110
200: - 0011010011 1111101101 101010101 110110101 01001111 11111001 1010001
208: 11011001 01111010 100011000 1000101100 10000000 00010010 100110010 1101011110
216: - 1101011101 100110101 00010001 10000111 1000101111 100010011 111111111
224: 1101111 0001100 01111110 100110000 0001010 10110010 111100110 010011000
232: - 001111011 110101011 10110001 0000011 100010101 00111111 0000001
240: 01101 010110 0011000 01110000 1011110 0111010 10101000 00001010
248: - 111100101 10011111 0010011 1011101 00110111 0011101 010101
```

#### Spectrum codebook set 1, coded precision 4, group 2

Symbols: 256. Values per symbol: 2. Bits per value: 4. Longest code length: 10.

```
  0: 01 11110 100010 0011000 1100100 11101100 00001000 100000000
  8: - 100000001 00001001 11101101 1100101 0011001 100011 11111
 16: 11010 110000 1010110 10011010 0001010 10010000 100101100 0010100110
 24: - 0010101001 100101111 10010011 0001111 10011111 1011001 111001
 32: 001110 1010100 10111100 110011110 10000010 101110110 0010101100 0010001000
 40: - 0010001011 0010101111 110011101 10010101 111010001 10111111 1010001
 48: 0000010 10011000 111010100 0010111000 101110000 001000110 0010010000 0001100000
 56: - 0001100111 0010010101 0010111101 101110011 0010110101 111010011 10011101
 64: 1010010 11101110 00110100 101110100 0010111010 0010011100 0010000000 0001000100
 72: - 0001000111 0001101101 0010011001 0010111111 101101111 10000101 0000001
 80: 11001100 00110110 101101100 0010110000 0010011010 0010000100 0001001110 0000111110
 88: - 0000110111 0001001011 0001101011 0010100001 0010110011 101101011 10000111
 96: 111010110 100000010 0010100100 0010010010 0001101000 0001001100 0000110100 0000110000
104: - 0000101101 0000111101 0001001001 0010000011 0010010111 0010101011 101101001
112: 0010110110 0010011110 0001101110 0001100100 0001000000 0000111000 0000101110 0000101010
120: - 0000101001 0000110011 0000111011 0001000011 0001100011 0010000111 0010100011
128: - - - - - - - -
136: - - - - - - - -
144: 0010110111 0010100010 0010000110 0001100010 0001000010 0000111010 0000110010 0000101000
152: - 0000101011 0000101111 0000111001 0001000001 0001100101 0001101111 0010011111
160: 111010111 101101000 0010101010 0010010110 0010000010 0001001000 0000111100 0000101100
168: - 0000110001 0000110101 0001001101 0001101001 0010010011 0010100101 100000011
176: 11001101 10000110 101101010 0010110010 0010100000 0001101010 0001001010 0000110110
184: - 0000111111 0001001111 0010000101 0010011011 0010110001 101101101 00110111
192: 1010011 0000000 10000100 101101110 0010111110 0010011000 0001101100 0001000110
200: - 0001000101 0010000001 0010011101 0010111011 101110101 00110101 11101111
208: 0000011 10011100 111010010 0010110100 101110010 0010111100 0010010100 0001100110
216: - 0001100001 0010010001 001000111 101110001 0010111001 111010101 10011001
224: 001111 1010000 10111110 111010000 10010100 110011100 0010101110 0010001010
232: - 0010001001 0010101101 101110111 10000011 110011111 10111101 1010101
240: 11011 111000 1011000 10011110 0001110 10010010 100101110 0010101000
248: - 0010100111 100101101 10010001 0001011 10011011 1010111 110001
```

#### Spectrum codebook set 1, coded precision 4, group 3

Symbols: 256. Values per symbol: 2. Bits per value: 4. Longest code length: 10.

```
  0: 10 0010 110000 0000000 0000010 00001100 0111010010 0110101110
  8: - 0110101111 0111010011 00001101 0000011 0000001 110001 0011
 16: 11110 00010 1110000 11001000 01111110 0111101000 0111000000 0101110110
 24: - 0101111111 0111000011 0111101011 11001111 11010011 1110011 01001
 32: 011000 1101010 11101100 111011110 110100010 0111001010 0110101010 0101100100
 40: - 0101101101 0110101101 0111010001 0111101111 111011101 11101011 1101101
 48: 11101000 11001010 110111110 0111001110 0111011010 0110110110 0101110000 0101010100
 56: - 0101010011 0101110011 0110110001 0111010111 0111010101 1101000011 11001101
 64: 11011100 01111000 1101000000 0111001100 0110111010 0110101000 0101010110 0101001000
 72: - 0101000101 0101011111 0110100001 0110111101 0111011001 0111101101 01111101
 80: 110111100 0111011100 0111000100 0110110010 0101111100 0101011010 0101001010 0000111010
 88: - 0000111001 0101000111 0101101011 0101111011 0110110101 0111001001 0111011111
 96: 0111000110 0110111000 0110100010 0101101000 0101100000 0101001100 0000101110 0000100100
104: - 0000100111 0000111101 0101010001 0101011101 0101101111 0110100111 0110111111
112: 0110100100 0101110100 0101100010 0101001110 0101000000 0000101100 0000101010 0000100010
120: - 0000100001 0000101001 0000111111 0101000011 0101011001 0101100111 0101111001
128: - - - - - - - -
136: - - - - - - - -
144: 0110100101 0101111000 0101100110 0101011000 0101000010 0000111110 0000101000 0000100000
152: - 0000100011 0000101011 0000101101 0101000001 0101001111 0101100011 0101110101
160: 0111000111 0110111110 0110100110 0101101110 0101011100 0101010000 0000111100 0000100110
168: - 0000100101 0000101111 0101001101 0101100001 0101101001 0110100011 0110111001
176: 110111101 0111011110 0111001000 0110110100 0101111010 0101101010 0101000110 0000111000
184: - 0000111011 0101001011 0101011011 0101111101 0110110011 0111000101 0111011101
192: 11011101 01111100 0111101100 0111011000 0110111100 0110100000 0101011110 0101000100
200: - 0101001001 0101010111 0110101001 0110111011 0111001101 1101000001 01111001
208: 11101001 11001100 1101000010 0111010100 0111010110 0110110000 0101110010 0101010010
216: - 0101010101 0101110001 0110110111 0111011011 0111001111 110111111 11001011
224: 011001 1101100 11101010 111011100 0111101110 0111010000 0110101100 0101101100
232: - 0101100101 0110101011 0111001011 110100011 111011111 11101101 1101011
240: 11111 01000 1110010 11010010 11001110 0111101010 0111000010 0101111110
248: - 0101110111 0111000001 0111101001 01111111 11001001 1110001 00011
```

#### Spectrum codebook set 1, coded precision 5, group 1

Symbols: 32. Values per symbol: 1. Bits per value: 5. Longest code length: 7.

```
  0: 110 1110 0110 0000 01010 00100 101100 010010
  8: 10100 10000 00110 101110 100100 010000 1001110 1001100
 16: - 1001101 1001111 010001 100101 101111 00111 10001
 24: 10101 010011 101101 00101 01011 0001 0111 1111
```

#### Spectrum codebook set 1, coded precision 5, group 2

Symbols: 32. Values per symbol: 1. Bits per value: 5. Longest code length: 8.

```
  0: 10 000 0110 11100 11000 111110 010110 010000
  8: 111100 110110 010100 1101010 0100110 0100100 11010010 11010000
 16: - 11010001 11010011 0100101 0100111 1101011 010101 110111
 24: 111101 010001 010111 111111 11001 11101 0111 001
```

#### Spectrum codebook set 1, coded precision 5, group 3

Symbols: 32. Values per symbol: 1. Bits per value: 5. Longest code length: 9.

```
  0: 11 010 1000 0000 10100 101110 001110 1011010
  8: 001010 001000 0011010 10110010 00110010 00110000 101100010 101100000
 16: - 101100001 101100011 00110001 00110011 10110011 0011011 001001
 24: 001011 1011011 001111 101111 10101 0001 1001 011
```

#### Spectrum codebook set 1, coded precision 6, group 1

Symbols: 64. Values per symbol: 1. Bits per value: 6. Longest code length: 8.

```
  0: 1101 0110 11100 10100 01010 00100 111110 101110
  8: 100010 001110 000110 000000 1011010 1001110 1000000 0100000
 16: 110000 110010 100100 010010 001100 000010 1111000 1011000
 24: 1000010 0100010 0001010 0001000 11110110 11110100 10011010 10011000
 32: - 10011001 10011011 11110101 11110111 0001001 0001011 0100011
 40: 1000011 1011001 1111001 000011 001101 010011 100101 110011
 48: 110001 0100001 1000001 1001111 1011011 000001 000111 001111
 56: 100011 101111 111111 00101 01011 10101 11101 0111
```

#### Spectrum codebook set 1, coded precision 6, group 2

Symbols: 64. Values per symbol: 1. Bits per value: 6. Longest code length: 9.

```
  0: 110 1110 0100 10100 10000 00110 00000 100110
  8: 011100 011000 000100 1011100 1001010 0111100 0010110 10111100
 16: 000110 001000 1011000 0111110 0110110 0010100 10110110 10110100
 24: 10010000 01101000 101111110 101111100 100100110 100100100 011010110 011010100
 32: - 011010101 011010111 100100101 100100111 101111101 101111111 01101001
 40: 10010001 10110101 10110111 0010101 0110111 0111111 1011001 001001
 48: 000111 10111101 0010111 0111101 1001011 1011101 000101 011001
 56: 011101 100111 00001 00111 10001 10101 0101 1111
```

#### Spectrum codebook set 1, coded precision 6, group 3

Symbols: 64. Values per symbol: 1. Bits per value: 6. Longest code length: 10.

```
  0: 111 000 1000 11010 10100 01100 110010 101110
  8: 011110 010100 1100010 1011010 0111010 0100110 0100000 10110010
 16: 0111000 0101100 0100010 11000000 01011110 01001010 110000110 110000100
 24: 101100000 010111010 010010010 010010000 1011000110 1011000100 0101110010 0101110000
 32: - 0101110001 0101110011 1011000101 1011000111 010010001 010010011 010111011
 40: 101100001 110000101 110000111 01001011 01011111 11000001 0100011 0101101
 48: 0111001 10110011 0100001 0100111 0111011 1011011 1100011 010101
 56: 011111 101111 110011 01101 10101 11011 1001 001
```

#### Spectrum codebook set 1, coded precision 7, group 1

Symbols: 128. Values per symbol: 1. Bits per value: 7. Longest code length: 9.

```
  0: 11110 10110 01100 00000 111000 110010 101000 100010
  8: 011100 010010 001110 000110 1110110 1101100 1100000 1001110
 16: 0111110 0101010 0100010 0011010 0010010 0001010 11111100 11011100
 24: 11000110 10101000 10010100 10000110 01011000 01000010 01000000 00101010
 32: 1101000 1111100 1101010 1010110 1001000 1000000 0101110 0101000
 40: 0010110 0010000 0001000 11101010 11011110 10101010 10011010 10010110
 48: 01111010 01111000 01011010 00110010 00110000 00101000 111111110 111111100
 56: 111010010 111010000 110001010 110001000 100110010 100110000 100001010 100001000
 64: - 100001001 100001011 100110001 100110011 110001001 110001011 111010001
 72: 111010011 111111101 111111111 00101001 00110001 00110011 01011011 01111001
 80: 01111011 10010111 10011011 10101011 11011111 11101011 0001001 0010001
 88: 0010111 0101001 0101111 1000001 1001001 1010111 1101011 1111101
 96: 1101001 00101011 01000001 01000011 01011001 10000111 10010101 10101001
104: 11000111 11011101 11111101 0001011 0010011 0011011 0100011 0101011
112: 0111111 1001111 1100001 1101101 1110111 000111 001111 010011
120: 011101 100011 101001 110011 111001 00001 01101 10111
```

#### Spectrum codebook set 1, coded precision 7, group 2

Symbols: 128. Values per symbol: 1. Bits per value: 7. Longest code length: 10.

```
  0: 000 0110 11000 10000 00100 111010 110100 101010
  8: 100110 010100 010000 1111110 1110010 1101110 1011100 1010010
 16: 1001010 0101100 0100100 0011000 11110100 11100000 11011010 10110110
 24: 10110010 10100000 01011110 01001110 00111000 00110100 111100110 110110010
 32: 11111010 0011110 11111000 11110000 10111110 10110100 10100010 10010000
 40: 01001100 00111010 111101110 111100100 111000110 110110000 101111000 101100010
 48: 100100110 100100100 010111000 001101100 1111011010 1111011000 1110001010 1110001000
 56: 1011110110 1011110100 1011000010 1011000000 0101110110 0101110100 0011011100 0011011110
 64: - 0011011111 0011011101 0101110101 0101110111 1011000001 1011000011 1011110101
 72: 1011110111 1110001001 1110001011 1111011001 1111011011 001101101 010111001 100100101
 80: 100100111 101100011 101111001 110110001 111000111 111100101 111101111 00111011
 88: 01001101 10010001 10100011 10110101 10111111 11110001 11111001 0011111
 96: 11111011 110110011 111100111 00110101 00111001 01001111 01011111 10100001
104: 10110011 10110111 11011011 11100001 11110101 0011001 0100101 0101101
112: 1001011 1010011 1011101 1101111 1110011 1111111 010001 010101
120: 100111 101011 110101 111011 00101 10001 11001 0111
```

#### Spectrum codebook set 1, coded precision 7, group 3

Symbols: 128. Values per symbol: 1. Bits per value: 7. Longest code length: 10.

```
  0: 001 1000 11110 11000 01100 00010 111010 110100
  8: 101100 011110 010110 010010 1110010 1101110 1011110 1010110
 16: 1010000 0111000 0100010 0000100 11100010 11011010 10111010 10101000
 24: 01110110 01010100 01010000 00000010 00000000 111000000 110110000 101010110
 32: 10100100 10100110 01110100 01010010 00000100 111000010 110110010 101110000
 40: 101010100 010101110 010101100 010000110 1011100110 1011100100 0100001010 0100001000
 48: 0100000110 0100000100 0100000010 0100000000 0000111110 0000111010 0000111100 0000111000
 56: 0000110110 0000110100 0000110010 0000110000 0000011110 0000011010 0000011100 0000011000
 64: - 0000011001 0000011101 0000011011 0000011111 0000110001 0000110011 0000110101
 72: 0000110111 0000111001 0000111101 0000111011 0000111111 0100000001 0100000011 0100000101
 80: 0100000111 0100001001 0100001011 1011100101 1011100111 010000111 010101101 010101111
 88: 101010101 101110001 110110011 111000011 00000101 01010011 01110101 10100111
 96: 10100101 101010111 110110001 111000001 00000001 00000011 01010001 01010101
104: 01110111 10101001 10111011 11011011 11100011 0000101 0100011 0111001
112: 1010001 1010111 1011111 1101111 1110011 010011 010111 011111
120: 101101 110101 111011 00011 01101 11001 11111 1001
```

