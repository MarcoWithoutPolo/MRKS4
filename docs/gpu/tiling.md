# GFX7 (Sea Islands) surface tiling specification (clean-room, Team A)

Status: functional specification of how the Sea Islands (GFX7 / "CI") GPU generation lays out
textures, render targets, depth buffers and display buffers in memory: for every tile mode,
the byte offset of an element at (x, y, slice, sample). It also gives the padding and alignment
rules that fix a surface's pitch, height and slice size. Team B implements a tiler/detiler from
this document alone. It is written in prose, tables and formulas only.

**Provenance (for audit only; implementers must not consult these):**

- Primary: the AMD address library shipped in Mesa 3D (`mesa/mesa` on
  gitlab.freedesktop.org), MIT licence, Mesa commit `cfe81d69fc100921f9b492eda89211a127166926`
  (2026-11-25). Only its GFX6/GFX7 path was used.
- Hardware descriptor fields: *AMD Sea Islands Series Instruction Set Architecture* (2013),
  section 8.2.5, table 8.11 (image resource T#). That PDF is in `reference/amd/`.
- Checked by running code written from this document's wording (in a scratch folder outside
  the repo): for every pipe configuration, bank count, bank width/height and aspect in
  section 7, every tile mode, element sizes 1–16 bytes, MSAA and tile split, the mapping from
  (x, y, slice, sample) to byte offset was tested to be one-to-one onto the padded surface.
  It is, except in the three cases in sections 15.1–15.3, which come from the source itself.
  All worked examples in section 14 come from that model, and one was also checked by hand.
- Independent review: a second reader compared this document against the source and
  re-derived about twenty of the section-14 offsets by hand. All match. Its findings on GFX7
  padding and mip rules (sections 5.6, 11, 12, 15) are incorporated.

**PS4-specific values are not given.** This document never states what the PS4 GPU programs
into its configuration registers. Section 3 lists those inputs; they stay parameters.

---

## 0. Conventions

- **Integers.** All quantities are non-negative integers. "÷" is division rounded down.
  "mod" is the non-negative remainder. "log2" is applied only to powers of two.
- **Bits.** `v[i]` is bit *i* of *v* (bit 0 = least significant). "⊕" is exclusive OR.
  "align(v, a)" is the smallest multiple of *a* that is ≥ *v*.
- **Elements.** An *element* is the unit the layout works in. For uncompressed formats it is
  one texel (pixel); for block-compressed formats it is one 4×4 block (section 2). Coordinates
  x and y are in elements. *E* is the element size in bytes: 1, 2, 4, 8 or 16.
- **Offsets.** Every offset in this document is a byte offset from the surface's base
  address (the start of mip level 0, slice 0, sample 0) unless stated otherwise. Section 10
  explains how the base address interacts with bank and pipe swizzle.
- **Coordinates.** x grows to the right, y grows downward, `slice` is the array index or
  depth (z) index, `sample` is the MSAA fragment index.
- **Pitch and height.** `pitch` and `height` always mean the **padded** values in elements
  (section 11), never the visible width and height.
- **Micro tile.** The basic 8×8-element tile. Thick modes stack 4 or 8 slices into one micro
  tile (8×8×4 or 8×8×8).

## 1. Symbols

| Symbol | Meaning | Values |
|---|---|---|
| E | bytes per element | 1, 2, 4, 8, 16 |
| S | samples (fragments) per pixel | 1, 2, 4, 8 (16 for some colour formats) |
| Th | micro tile thickness of the tile mode | 1, 4, 8 (table 4.1) |
| I | pipe interleave size in bytes | 256 or 512 (GB_ADDR_CONFIG) |
| R | DRAM row size in bytes | 1024, 2048 or 4096 (GB_ADDR_CONFIG) |
| P | number of pipes of the surface | 2, 4, 8, 16 (from PIPE_CONFIG, table 6.1) |
| B | number of banks | 2, 4, 8, 16 |
| BW | bank width, in micro tiles | 1, 2, 4, 8 |
| BH | bank height, in micro tiles | 1, 2, 4, 8 |
| MA | macro tile aspect ratio | 1, 2, 4, 8 |
| TS | tile split size in bytes | 64 … 4096, never more than R |

## 2. Elements and formats

1. **Uncompressed formats.** One element is one texel. E is the format's size: 1 byte (8-bit
   formats), 2, 4, 8 or 16 bytes.
2. **Block-compressed formats (BC1–BC7).** One element is one 4×4 block. E = 8 for BC1 and
   BC4, E = 16 for BC2, BC3, BC5, BC6H and BC7. The element grid is ⌈width/4⌉ × ⌈height/4⌉, and
   x, y address blocks.
3. **96-bit (12-byte) formats** such as R32G32B32 can only use the two linear modes. They are
   laid out as a surface of 4-byte elements whose width is three times the texel width: texel
   x occupies elements 3x, 3x+1 and 3x+2. The pitch is held in those 4-byte units, so the pitch
   in texels is pitch ÷ 3. There is no tiled layout for 12-byte elements.
4. **Sub-byte formats** (1-bit) are linear only. They are out of scope.
5. Throughout the tiling equations only E matters, never the channel layout.

## 3. Hardware configuration inputs (parameters)

The layout depends on three sets of values that the system programs into the GPU. Their PS4
values are not part of this document; an implementation must take them as inputs.

### 3.1 GB_ADDR_CONFIG (one 32-bit register, global)

| Bits | Field | Meaning |
|---|---|---|
| 2:0 | NUM_PIPES | total pipes in the chip, log2. Informative only: each surface takes its pipe count from its own PIPE_CONFIG. |
| 6:4 | PIPE_INTERLEAVE_SIZE | 0 → I = 256 bytes, 1 → I = 512 bytes. Other values are invalid. |
| 10:8 | BANK_INTERLEAVE_SIZE | not used by the GFX7 layout. Bank interleave is always 1 (see 15.10). |
| 13:12 | NUM_SHADER_ENGINES | not used by the layout |
| 18:16 | SHADER_ENGINE_TILE_SIZE | not used by the layout |
| 29:28 | ROW_SIZE | 0 → R = 1 KiB, 1 → R = 2 KiB, 2 → R = 4 KiB. Other values are invalid. |

### 3.2 Tile mode table (GB_TILE_MODE0 … GB_TILE_MODE31)

Thirty-two 32-bit registers. A surface selects one entry by its *tile index* (0–31). On a
texture, the index is the 5-bit "tiling index" field of the image descriptor (T# bits 120:116).
On render targets and depth buffers, it is the tile-mode-index field of the corresponding
render-state register. On GFX7 the fields that matter are:

| Bits | Field | Meaning on GFX7 |
|---|---|---|
| 5:2 | ARRAY_MODE | tile mode, table 4.1 |
| 10:6 | PIPE_CONFIG | pipe configuration, table 6.1 |
| 13:11 | TILE_SPLIT | depth entries only: TS = 64 × 2^TILE_SPLIT bytes (64 … 4096) |
| 24:22 | MICRO_TILE_MODE_NEW | micro tile mode, table 5.1 |
| 26:25 | SAMPLE_SPLIT | non-depth entries only: split factor 2^SAMPLE_SPLIT (1, 2, 4, 8) |

Bits 1:0 (an older micro-tile-mode field) and bits 21:14 (bank width/height, aspect and bank
count, used by the previous generation) are ignored on GFX7. Bank parameters come from the
macro tile mode table instead (section 3.3). The ISA document's description of the T# tiling
index lists those older fields; that description is from the previous generation (see 15.8).

### 3.3 Macro tile mode table (GB_MACROTILE_MODE0 … GB_MACROTILE_MODE15)

Sixteen 32-bit registers. Entries 0–7 are for ordinary 2D/3D modes and entries 8–15 are for
PRT (partially resident texture) modes. Section 8.1 gives the rule that picks one.

| Bits | Field | Value |
|---|---|---|
| 1:0 | BANK_WIDTH | BW = 2^field |
| 3:2 | BANK_HEIGHT | BH = 2^field |
| 5:4 | MACRO_TILE_ASPECT | MA = 2^field |
| 7:6 | NUM_BANKS | B = 2^(field + 1), i.e. 2, 4, 8, 16 |

### 3.4 Per-surface inputs

- Tile index (selects a GB_TILE_MODE entry), element size E, sample count S.
- Width, height and slice count (array size or depth), from which section 11 derives the
  padded pitch and height. Most PS4 descriptors carry the pitch explicitly. If a pitch is
  given, use it, provided it obeys section 11.
- Base address. Its low bits may carry a pipe/bank swizzle (section 10).
- Whether the surface is a depth/stencil surface. Depth entries use the "depth" micro tile
  mode, which also changes how samples are ordered (section 9.2).

## 4. Tile modes (ARRAY_MODE)

**Table 4.1: ARRAY_MODE values on GFX7.**

| Value | Name | Class | Th | Pipe/bank slice rotation |
|---|---|---|---|---|
| 0 | LINEAR_GENERAL | linear | 1 | – |
| 1 | LINEAR_ALIGNED | linear | 1 | – |
| 2 | 1D_TILED_THIN1 | 1D (micro tiled) | 1 | – |
| 3 | 1D_TILED_THICK | 1D (micro tiled) | 4 | – |
| 4 | 2D_TILED_THIN1 | 2D (macro tiled) | 1 | bank rotation per slice |
| 5 | PRT_TILED_THIN1 | 2D, PRT, no rotation | 1 | none; pipe/bank use coordinates wrapped to one macro tile |
| 6 | PRT_2D_TILED_THIN1 | 2D, PRT | 1 | none per slice (tile-split rotation only) |
| 7 | 2D_TILED_THICK | 2D | 4 | bank rotation per Th-slice group |
| 8 | 2D_TILED_XTHICK | 2D | 8 | bank rotation per Th-slice group |
| 9 | PRT_TILED_THICK | 2D, PRT, no rotation | 4 | none; wrapped coordinates |
| 10 | PRT_2D_TILED_THICK | 2D, PRT | 4 | none |
| 11 | PRT_3D_TILED_THIN1 | 2D, PRT | 1 | none per slice (tile-split rotation only) |
| 12 | 3D_TILED_THIN1 | 2D | 1 | pipe and bank rotation per slice |
| 13 | 3D_TILED_THICK | 2D | 4 | pipe and bank rotation per Th-slice group |
| 14 | 3D_TILED_XTHICK | 2D | 8 | pipe and bank rotation per Th-slice group |
| 15 | PRT_3D_TILED_THICK | 2D, PRT | 4 | none |

"2D" in the class column means macro tiled: the address uses pipes and banks (section 8).
Section 8.6 gives the rotation rules exactly. "Per Th-slice group" means the rotation counts
slice ÷ Th, not slice.

**Mode differences, in brief:**

- *Linear general:* rows of elements, no alignment.
- *Linear aligned:* rows of elements with padded pitch and slice (section 11.1).
- *1D:* the surface is a row-major grid of micro tiles. Each micro tile is a contiguous block
  of 64 × Th × E × S bytes.
- *2D/3D/PRT:* micro tiles are spread across pipes and banks. Consecutive micro tiles go to
  different pipe/bank channels. A *macro tile* is the rectangle that covers each pipe/bank
  combination exactly once (possibly several micro tiles each, BW × BH).

## 5. Micro tile modes and element order inside a micro tile

### 5.1 Micro tile modes (MICRO_TILE_MODE_NEW)

**Table 5.1.**

| Value | Name | Pixel order inside the micro tile | Sample order |
|---|---|---|---|
| 0 | display | table 5.2, depends on E | per-sample planes |
| 1 | thin (non-displayable) | table 5.3 | per-sample planes |
| 2 | depth | table 5.3 (same as thin) | samples interleaved per pixel |
| 3 | rotated | table 5.4, depends on E | per-sample planes |
| 4 | thick | table 5.5, depends on E; thick modes only | per-sample planes |

Thick tile modes (Th > 1) normally use micro tile mode 4. A table entry may instead pair a
thick ARRAY_MODE with micro tile mode 1 ("thin"). The pixel index is then table 5.3 plus the
slice bits of section 5.6.

**E = 16 is restricted.** Rotated mode has no E = 16 row. Table 5.2 does list an E = 16 row
for display mode. The reference nevertheless requires E = 16 tiled surfaces to be
non-displayable (thin), so display mode with E = 16 should not occur in practice.

### 5.2 Pixel index

Inside a micro tile, the element at (x, y, slice) has a *pixel index* `p` from 0 to 64·Th − 1.
Each bit of `p` is one bit of x mod 8, y mod 8 or (for thick modes) slice mod Th. The tables
below give, for each bit of `p` from bit 0 upward, which coordinate bit it is. `x0` means
`x[0]`, `y2` means `y[2]`, `z1` means `slice[1]`.

**Table 5.2: display micro tile mode.**

| E (bytes) | p0 | p1 | p2 | p3 | p4 | p5 |
|---|---|---|---|---|---|---|
| 1 | x0 | x1 | x2 | y1 | y0 | y2 |
| 2 | x0 | x1 | x2 | y0 | y1 | y2 |
| 4 | x0 | x1 | y0 | x2 | y1 | y2 |
| 8 | x0 | y0 | x1 | x2 | y1 | y2 |
| 16 | y0 | x0 | x1 | x2 | y1 | y2 |

**Table 5.3: thin and depth micro tile modes (all E).**

| p0 | p1 | p2 | p3 | p4 | p5 |
|---|---|---|---|---|---|
| x0 | y0 | x1 | y1 | x2 | y2 |

This is a Morton (Z-order) curve over the 8×8 tile.

**Table 5.4: rotated micro tile mode.**

| E (bytes) | p0 | p1 | p2 | p3 | p4 | p5 |
|---|---|---|---|---|---|---|
| 1 | y0 | y1 | y2 | x1 | x0 | x2 |
| 2 | y0 | y1 | y2 | x0 | x1 | x2 |
| 4 | y0 | y1 | x0 | y2 | x1 | x2 |
| 8 | y0 | x0 | y1 | x1 | x2 | y2 |

Rotated mode is the display order with x and y exchanged (except E = 8, which is listed as
is). It is only defined for Th = 1.

**Table 5.5: thick micro tile mode (Th = 4 or 8).**

| E (bytes) | p0 | p1 | p2 | p3 | p4 | p5 | p6 | p7 |
|---|---|---|---|---|---|---|---|---|
| 1, 2 | x0 | y0 | x1 | y1 | z0 | z1 | x2 | y2 |
| 4 | x0 | y0 | x1 | z0 | y1 | z1 | x2 | y2 |
| 8, 16 | x0 | y0 | z0 | x1 | y1 | z1 | x2 | y2 |

### 5.6 Slice bits for thick and extra-thick modes

- In a thick or extra-thick mode (Th = 4 or 8) whose micro tile mode is **not** "thick",
  bit p6 = z0 and p7 = z1, appended after the six bits of tables 5.2–5.4.
- For Th = 8 (XTHICK modes), whatever the micro tile mode, bit p8 = z2.
- For Th = 1, p has 6 bits and the slice does not enter p.

## 6. Pipe configurations

### 6.1 PIPE_CONFIG values

The name P*n*_*AxB*_*CxD* gives the pipe count *n*. The rest names the footprint of the pipe
pattern. The table also fixes the field value and the pipe equations (section 6.2).

**Table 6.1.**

| PIPE_CONFIG | Name | P | pipe bit 0 | pipe bit 1 | pipe bit 2 | pipe bit 3 |
|---|---|---|---|---|---|---|
| 0 | P2 | 2 | x3⊕y3 | – | – | – |
| 4 | P4_8x16 | 4 | x4⊕y3 | x3⊕y4 | – | – |
| 5 | P4_16x16 | 4 | x3⊕y3⊕x4 | x4⊕y4 | – | – |
| 6 | P4_16x32 | 4 | x3⊕y3⊕x4 | x4⊕y5 | – | – |
| 7 | P4_32x32 | 4 | x3⊕y3⊕x5 | x5⊕y5 | – | – |
| 8 | P8_16x16_8x16 | 8 | x4⊕y3⊕x5 | x3⊕y5 | 0 (see 15.2) | – |
| 9 | P8_16x32_8x16 | 8 | x4⊕y3⊕x5 | x3⊕y4 | x4⊕y5 | – |
| 10 | P8_32x32_8x16 | 8 | x4⊕y3⊕x5 | x3⊕y4 | x5⊕y5 | – |
| 11 | P8_16x32_16x16 | 8 | x3⊕y3⊕x4 | x5⊕y4 | x4⊕y5 | – |
| 12 | P8_32x32_16x16 | 8 | x3⊕y3⊕x4 | x4⊕y4 | x5⊕y5 | – |
| 13 | P8_32x32_16x32 | 8 | x3⊕y3⊕x4 | x4⊕y6 | x5⊕y5 | – |
| 14 | P8_32x64_32x32 | 8 | x3⊕y3⊕x5 | x6⊕y5 | x5⊕y6 | – |
| 16 | P16_32x32_8x16 | 16 | x4⊕y3 | x3⊕y4 | x5⊕y6 | x6⊕y5 |
| 17 | P16_32x32_16x16 | 16 | x3⊕y3⊕x4 | x4⊕y4 | x5⊕y6 | x6⊕y5 |

Values 1–3 and 15 are unused.

### 6.2 Reading the pipe equations

In table 6.1, `x3 … x6` are bits 0–3 of the **micro tile column** ⌊x / 8⌋, and `y3 … y6` are
bits 0–3 of the micro tile row ⌊y / 8⌋. In other words, `x3` is `x[3]`, `x4` is `x[4]`, and
so on: element-coordinate bits 3–6. The pipe of the micro tile is

  pipe = Σ bit_k × 2^k, over the bits listed for the configuration.

The x and y used here are the element coordinates. For the "no rotation" PRT modes (ARRAY_MODE
5 and 9) they are first reduced to x mod MTW and y mod MTH (section 8.2).

## 7. Validity rules for bank parameters

A 2D/3D/PRT surface's parameters must satisfy all of the following. A correctly programmed
table always does (see 15.5 for what the reference does otherwise):

1. B ∈ {2, 4, 8, 16}; BW, BH, MA ∈ {1, 2, 4, 8}; MA ≤ B; P × B ≥ 4.
2. Let the *tile size* be TSZ = min(TS, 64 × Th × E × S).
3. BH must be a multiple of max(1, I ÷ (TSZ × BW)).
4. For single-sample surfaces, MA must be a multiple of max(1, I ÷ (TSZ × P × BW)).
5. TSZ × BW × BH ≤ R.
6. For PIPE_CONFIG P4_32x32 and P8_32x64_32x32, BW must be 1 and MA must be at least 2.
   Otherwise the layout is not one-to-one (sections 15.1 and 15.3).

## 8. Macro-tiled address (ARRAY_MODE 4–15)

### 8.1 Deriving TS, and choosing the macro tile mode entry

1. Let the one-sample micro tile size be T1 = 64 × Th × E bytes.
2. **Tile split TS.**
   - Depth entries (micro tile mode 2): TS = 64 × 2^TILE_SPLIT.
   - All other entries: TS = max(256, 2^SAMPLE_SPLIT × T1).
   - In both cases, TS is then reduced to min(TS, R).
3. **Tile bytes for selection.** TB = min(TS, S × T1), raised to at least 64. (For an FMASK
   surface, S is taken as 1 here.)
4. **Macro entry index.** m = log2(TB ÷ 64), i.e. 0 for 64-byte tiles up to 6 for 4096. For
   PRT surfaces (ARRAY_MODE 5, 6, 9, 10, 11, 15, or a surface flagged as partially resident),
   add 8.
5. BW, BH, MA and B come from GB_MACROTILE_MODE*m*. P comes from the tile entry's PIPE_CONFIG.

### 8.2 Derived sizes

- Micro tile bytes: MTB = 64 × Th × E × S.
- If **MTB > TS and Th = 1**, the micro tile is *split*:
  - SPT = MTB ÷ TS slices per tile;
  - the working tile size MTB′ = TS.
- Otherwise there is no split: SPT = 1 and MTB′ = MTB. Thick modes never split.
- Macro tile width MTW = 8 × BW × P × MA elements.
- Macro tile height MTH = (8 × BH × B) ÷ MA elements.
- Bytes of one macro tile *per pipe-and-bank channel*: MCB = MTB′ × (MTW ÷ 8) × (MTH ÷ 8) ÷ (P × B).
  This equals MTB′ × BW × BH.
- Macro tiles per row: MPR = pitch ÷ MTW. The pitch must be a multiple of MTW, and the padded
  height a multiple of MTH (section 11.3).
- Bytes per slice, per channel: SB = MPR × (height ÷ MTH) × MCB.

### 8.3 Element offset inside the micro tile

1. p = pixel index of (x, y, slice) per section 5.
2. Bit offset, depending on sample order (table 5.1):
   - **Per-sample planes** (display, thin, rotated, thick): each sample occupies its own
     64·Th-element plane inside the micro tile.
     eo = sample × (64 × Th × E) + p × E.
   - **Interleaved** (depth): the S samples of one pixel sit next to each other.
     eo = p × E × S + sample × E.
3. If the micro tile is split (8.2): tss = eo ÷ TS, then eo = eo mod TS. Otherwise tss = 0.
   `tss` is the *tile-split slice*.

### 8.4 Linear offset before pipe/bank insertion

- Macro tile offset: MO = ((y ÷ MTH) × MPR + (x ÷ MTW)) × MCB.
- Slice offset: SO = SB × (tss + SPT × (slice ÷ Th)).
- Micro tile position within the bank-width × bank-height block:
  - tile row tr = (y ÷ 8) mod BH;
  - tile column tc = ((x ÷ 8) ÷ P) mod BW;
  - MO_t = (tr × BW + tc) × MTB′.
- Total: L = SO + MO + MO_t + eo.

### 8.5 Pipe

Compute the pipe from table 6.1 using (x, y). For ARRAY_MODE 5 and 9 (PRT, no rotation), use
(x mod MTW, y mod MTH) instead, for both pipe and bank. Then:

- **3D modes** (ARRAY_MODE 12, 13, 14) only: the pipe rotation is
  pr = max(1, P ÷ 2 − 1) × (slice ÷ Th). The PRT_3D modes (11, 15) get no pipe rotation in the
  address.
- pipe = pipe_eq ⊕ ((pipe_swizzle + pr) mod P). Here pr = 0 for all non-3D modes, and
  pipe_swizzle comes from section 10 (0 if none).

### 8.6 Bank

1. Bank tile coordinates:
   - bx = x ÷ (8 × BW × P);
   - by = y ÷ (8 × BH).
   Use the wrapped (x, y) for ARRAY_MODE 5 and 9 as in 8.5. Name their bits x3 = bx[0],
   x4 = bx[1], x5 = bx[2], x6 = bx[3], y3 = by[0], …, y6 = by[3].
2. Bank equation (table 8.1):

**Table 8.1.**

| B | bank bit 0 | bank bit 1 | bank bit 2 | bank bit 3 |
|---|---|---|---|---|
| 2 | x3⊕y3 | – | – | – |
| 4 | x3⊕y4 | x4⊕y3 | – | – |
| 8 | x3⊕y5 | x4⊕y4⊕y5 | x5⊕y3 | – |
| 16 | x3⊕y6 | x4⊕y5⊕y6 | x5⊕y4 | x6⊕y3 |

3. **Extra term for two pipe configurations.** If PIPE_CONFIG is P4_32x32 or
   P8_32x64_32x32 and BW = 1, replace bank bit 0 by bank0 ⊕ t[1] ⊕ t[2], where t = x ÷ 8 (the
   micro tile column, *not* bx). This specification uses replacement (XOR). The reference
   instead ORs the new value into bit 0. Section 15.1 explains why replacement is believed
   correct.
4. **Slice rotation** `sr`:
   - 2D modes (ARRAY_MODE 4, 7, 8): sr = (B ÷ 2 − 1) × (slice ÷ Th).
   - 3D modes (12, 13, 14): sr = (max(1, P ÷ 2 − 1) × (slice ÷ Th)) ÷ P, multiplying first
     and then dividing.
   - All PRT modes (5, 6, 9, 10, 11, 15): sr = 0.
5. **Tile-split rotation** `tr2`:
   - ARRAY_MODE 4, 12, 6, 11 (the thin 2D, 3D, PRT_2D and PRT_3D modes): tr2 = (B ÷ 2 + 1) × tss.
   - All others: 0.
6. bank = ((bank_eq ⊕ (bank_swizzle + sr)) ⊕ tr2) mod B.
   - The swizzle and slice rotation are **added** before the XOR, and the result is reduced
     mod B only at the end.
   - bank_swizzle comes from section 10 (0 if none).

### 8.7 Final offset

Let i = log2(I), q = log2(P), b = log2(B). The byte offset is L with the pipe and bank numbers
inserted above the low i bits:

  offset = (L mod I) + pipe × I + bank × I × P + (L ÷ I) × I × P × B.

In bit terms, the offset is laid out from the least significant bit upward as follows:
- the low *i* bits of L;
- the *q* pipe bits;
- the *b* bank bits;
- the remaining bits of L (L shifted right by *i*).

## 9. Micro-tiled (1D) and linear addresses

### 9.1 1D modes (ARRAY_MODE 2 and 3)

There are no pipes or banks: micro tiles are stored one after another in row-major order.

- Micro tile bytes: MTB = 64 × Th × E × S.
- Slice bytes: SB1 = pitch × height × Th × E × S. These are the bytes of one Th-slice group.
- Micro tiles per row: pitch ÷ 8.
- p = pixel index per section 5. eo is as in 8.3, with per-sample planes or interleaving
  chosen by the micro tile mode. 1D modes never split.
- offset = (slice ÷ Th) × SB1 + ((y ÷ 8) × (pitch ÷ 8) + (x ÷ 8)) × MTB + eo.

### 9.2 Sample order recap

The sample order only matters for MSAA (S > 1):

- **Colour surfaces** (display, thin, rotated, thick): all elements of sample 0 come first
  (64·Th × E bytes), then all of sample 1, and so on, inside every micro tile.
- **Depth surfaces** (micro tile mode 2): the S samples of one pixel are adjacent.

### 9.3 Linear modes (ARRAY_MODE 0 and 1)

offset = ((slice + sample × slices) × pitch × height + y × pitch + x) × E

`slices` is the surface's slice count. Linear MSAA does not occur on real hardware. The sample
term is given only for completeness.

## 10. Bank and pipe swizzle from the base address

A macro-tiled surface may carry a *tile swizzle*: a pipe and bank offset used to spread
different surfaces or array slices across channels. It is held in the low bits of the base
address, which are otherwise zero because of the base alignment (section 11.3).

- Let A be the base address in bytes (T# base address field × 256).
- pipe_swizzle = (A ÷ I) mod P.
- bank_swizzle = (A ÷ (I × P)) mod B.
- The surface's data starts at A with those swizzle bits cleared, i.e.
  A − pipe_swizzle × I − bank_swizzle × I × P. The swizzles then enter sections 8.5 and 8.6.

Equivalently, for slice 0 and modes without rotation, the hardware result equals the
unswizzled offset with its pipe field XORed by pipe_swizzle and its bank field XORed by
bank_swizzle. Linear and 1D surfaces have no swizzle. How the PS4 driver uses swizzle is
open (15.4).

**Per-slice swizzle convention (informative).** A driver that addresses each slice of an array
as a separate surface can bake the slice rotation into that slice's swizzle:

- 2D modes: bank_swizzle′ = (bank_swizzle + (slice ÷ Th) × (B ÷ 2 − 1)) mod B.
- 3D modes:
  - pipe_swizzle′ = (pipe_swizzle + (slice ÷ Th) × pr1) mod P;
  - bank_swizzle′ = (bank_swizzle + ((slice ÷ Th) × pr1) ÷ P) mod B;
  - here pr1 = 1 if P < 4, else P ÷ 2 − 1.

These per-slice formulas are not used when the whole array is addressed through section 8.

## 11. Padding and alignment

The rules below give each mode's pitch alignment (PA), height alignment (HA) and base address
alignment (BA). Every PA and HA here is a power of two, so align(v, a) is plain rounding up.
After rounding, some modes enlarge the pitch further, by repeatedly adding PA, until a size
condition holds. Height and slice counts are first rounded up to HA and to Th respectively.

### 11.1 Linear aligned (ARRAY_MODE 1)

- BA = I.
- PA = max(8, 64 ÷ E) elements. Display surfaces: see 11.4.
- HA = 1.
- **Slice rule.** Let G = max(64, I ÷ E) elements. Starting from pitch = align(width, PA),
  add PA to the pitch until pitch × height × S is a multiple of G.
- Slice size = pitch × height × E × S bytes.

Linear general (ARRAY_MODE 0): BA = E (which is 1 for E = 1), PA = HA = 1 (32 for display or
overlay surfaces, 11.4), no slice rule. Colour surfaces read in more than one row still need a
pitch that is a multiple of 8.

### 11.2 1D tiled (ARRAY_MODE 2 and 3)

- BA = I.
- PA = 8 elements; display surfaces: see 11.4.
- HA = 8.
- Slices are rounded up to a multiple of Th.
- **Slice rule.** Add PA to the pitch until pitch × height × E × S × Th is a multiple of BA.
- **Depth with stencil (informative).** When a depth buffer shares its layout with an 8-bit
  stencil plane, the pitch is additionally grown, again in steps of PA, until pitch × height
  (the stencil plane's slice size) is a multiple of BA.
- Slice size (logical, one slice) = pitch × height × E × S bytes. The physical stride between
  slice groups is Th times that (section 9.1).

### 11.3 2D/3D/PRT (ARRAY_MODE 4–15)

- PA = MTW (= 8 × BW × P × MA) elements; display surfaces: see 11.4.
- HA = MTH (= 8 × BH × B ÷ MA) elements.
- Slices are rounded up to a multiple of Th.
- BA = P × BW × B × BH × TSZ bytes, where TSZ = min(TS, 64 × Th × E × S) as in section 7.
- **PRT surfaces.** On GFX7 there is no extra PA/BA multiplication for PRT surfaces. (The
  previous generation multiplies PA and BA so that one PRT tile is 64 KiB; GFX7 does not.)
  A 64 KiB PRT tile is reached only by choosing a suitable tile index (section 12).
- Slice size = pitch × height × E × S bytes. For the 12-byte case E is rounded up to a power
  of two, but that case cannot occur here (section 2).
- Total size = slice size × padded slice count.

### 11.4 Display and overlay surfaces

For display and overlay surfaces in every mode, PA is rounded up to a multiple of 32 elements,
because the display engine ignores the low 5 bits of the pitch register. Display surfaces only
(not overlay) then get PA = max(PA, minimum), where the minimum is a system-wide pitch
alignment. The PS4 value of that minimum is an open parameter (15.12).

### 11.5 Mip levels and when 2D becomes 1D (informative)

Mip-chain placement is outside this document (15.7). The tile mode actually used by a level is
in scope, because it changes the address function. These rules come from the reference's
surface-size computation. When a level is addressed through an explicit tile index, the
table's mode is used as is.

1. **Large thick tiles (every level, including level 0).** If 64 × Th × E > R:
   - 2D_XTHICK becomes 2D_THICK if 32 × Th × E ≤ R, otherwise 2D_THIN1;
   - 3D_XTHICK likewise becomes 3D_THICK or 3D_THIN1;
   - 2D_THICK becomes 2D_THIN1, and 3D_THICK becomes 3D_THIN1;
   - PRT_TILED_THICK, PRT_2D_TILED_THICK and PRT_3D_TILED_THICK become their THIN1
     counterparts.
   1D_THICK is not affected.
2. **Few slices.** On GFX7 a thick mode is **not** reduced to thin when a level has fewer
   slices than Th. The slice count is padded up to Th instead (11.2, 11.3). The previous
   generation did reduce it; do not copy that rule.
3. **Small levels (level > 0 only).** The comparisons below use the level's own unpadded
   size: width = max(1, base pitch ÷ 2^level) and the level's height. A thin macro-tiled mode
   falls back to 1D_THIN1 if any of these holds:
   - width < MTW;
   - height < MTH;
   - I > TSZ × P × BW × MA;
   - I > TSZ × BW × BH.
   Here TSZ = min(TS, 64 × Th × E × S).
4. A thick macro-tiled mode at level > 0 falls back to 1D_THICK if width < MTW or
   height < MTH.

## 12. Choosing a tile index (informative)

Normally the tile index is given (by the T# or by render state). An implementation only needs
the rules in sections 3–11. For reference, the table layout that AMD's GFX7 drivers program,
and that the reference library assumes, uses the indices below. **These meanings are a
convention, not a hardware rule, and the PS4 table may differ.** Read the actual
GB_TILE_MODE*n* values; do not rely on this list.

| Index | Intended use |
|---|---|
| 0–4 | depth, 2D thin. Texture-readable or non-split depth surfaces pick by tile size: 64/128/256/512/≥1024 bytes. Other depth surfaces pick by sample count: 1 → 0, 2 or 4 → 1, 8 → 2. |
| 5 | depth, 1D thin |
| 6 | depth, PRT thin |
| 7 | depth, PRT thin (alternative, see below) |
| 8 | linear aligned |
| 9 | display, 1D thin |
| 10 | display, 2D thin |
| 11 | display, PRT thin |
| 12 | display, PRT thin (alternative, see below) |
| 13 | thin, 1D |
| 14 | thin, 2D |
| 15 | thin, 3D |
| 16 | thin, PRT |
| 17 | thin, PRT (alternative, see below) |
| 18 | 1D thick with thin micro mode |
| 19 | 1D thick |
| 20 | 2D thick |
| 21 | 3D thick |
| 22 | PRT thick |
| 23 | PRT thick (alternative, see below) |
| 24 | 2D thick with thin micro mode |
| 25 | 2D extra-thick |
| 26 | 3D extra-thick |
| 27 | rotated, 1D thin |
| 28 | rotated, 2D thin |
| 29 | rotated, PRT thin |
| 30 | rotated, PRT_2D thin |
| 31 | (not chosen by the reference's selection rules) |

Under this convention:

- Thick tile modes take micro tile mode "thick", except entries 18 and 24.
- 16-byte elements and FMASK use "thin".
- 3D_THIN and PRT_3D_THIN have only thin entries.
- Depth and stencil always use "depth".
- **Alternative PRT entries.** On parts with 8 or more pipes, a PRT entry (6, 11, 16, 22 or
  29) may be followed by an alternative entry with the same PRT mode (7, 12, 17, 23 or 30).
  The alternative is used when the primary entry's macro tile,
  E × 64 × S × Th × P × B × BW × BH bytes, is not 64 KiB. If entry 30 holds a PRT_TILED_THIN1
  rotated mode, it serves as 29's alternative.
- **PRT_2D and PRT_3D modes.** The reference treats PRT_2D_* and PRT_3D_* as unsupported on
  GFX7 when sizing a new surface, and replaces them with PRT_TILED_THIN1 or PRT_TILED_THICK.
  Given an explicit tile index, the address function still honours them (see 15.11).

## 13. Implementation notes (informative)

- **Detiling a whole surface.** It is enough to evaluate the address function for each
  element. Section 8 is one-to-one over the padded surface, so tiled → linear and
  linear → tiled are the same mapping read in two directions.
- **Faster paths.**
  - Inside one micro tile, the offsets of the 64·Th elements form a fixed permutation for a
    given (E, micro tile mode, sample order), so it can be precomputed.
  - For 2D modes, the pipe depends only on bits 3–6 of x and y, and the bank only on bits of
    bx and by. The whole channel pattern therefore repeats every 8 macro tiles at most in each
    direction.
- **Do not** assume the pipe and bank fields of section 8.7 are plain bit-slices of x and y.
  The swizzle, rotations and the 15.1 term all modify them.
- All arithmetic fits in 64-bit unsigned integers. The pipe and bank fields never overlap
  L's bits, so "+" and bitwise OR give the same result in 8.7.

## 14. Worked examples (test vectors)

All of these use **illustrative** configurations. They are not PS4 values. Offsets are
decimal, with hex in parentheses.

### 14.1 Configuration E1 (used unless stated)

- **GB_ADDR_CONFIG:** I = 256 bytes; R = 4096 bytes (it only limits TS here).
- **Pipes:** PIPE_CONFIG 12 (P8_32x32_16x16), so P = 8.
- **Banks:** B = 16, BW = 1, BH = 1, MA = 2.
- **Element size:** E = 4 (e.g. R8G8B8A8), so T1 = 256 bytes.
- **Tile split:** TS = 1024 bytes. For a non-depth entry this is SAMPLE_SPLIT = 2 (factor 4 ×
  256 = 1024).
- **Surface:** pitch = 256, height = 128, single sample, no swizzle.

Derived values:

- MTW = 8 × 1 × 8 × 2 = 128;
- MTH = 8 × 1 × 16 ÷ 2 = 64;
- MTB′ = 256, MCB = 256;
- MPR = 2, SB = 2 × 2 × 256 = 1024.

The constraints of section 7 hold: TSZ = 256; BH multiple of max(1, 256÷256) = 1; MA multiple
of 1; 256 × 1 × 1 ≤ 4096.

**Hand-worked case: 2D_TILED_THIN1, thin micro mode, (x, y, slice) = (13, 5, 1).**

1. **Pixel index.**
   - x mod 8 = 5 gives x0 = 1, x1 = 0, x2 = 1.
   - y mod 8 = 5 gives y0 = 1, y1 = 0, y2 = 1.
   - Table 5.3 order (x0 y0 x1 y1 x2 y2) = (1 1 0 0 1 1), so p = 1 + 2 + 16 + 32 = 51.
2. **Element offset.** eo = 51 × 4 = 204. No split, since 256 ≤ 1024: tss = 0.
3. **Linear offset before insertion.**
   - SO = 1024 × (0 + 1 × 1) = 1024.
   - MO = 0 (macro tile 0,0).
   - Micro tile position: tr = 0 and tc = (1 ÷ 8) mod 1 = 0, so MO_t = 0.
   - L = 1024 + 204 = 1228.
4. **Pipe.**
   - Micro tile column 1 gives x3 = 1, x4 = x5 = 0; row 0 gives y3 = y4 = y5 = 0.
   - bit0 = x3⊕y3⊕x4 = 1, bit1 = x4⊕y4 = 0, bit2 = x5⊕y5 = 0, so pipe = 1.
   - 2D mode, so no pipe rotation.
5. **Bank.**
   - bx = 13 ÷ 64 = 0 and by = 5 ÷ 8 = 0, so bank_eq = 0.
   - sr = (16÷2 − 1) × 1 = 7; tr2 = 0.
   - bank = (0 ⊕ (0 + 7)) mod 16 = 7.
6. **Final offset.**
   - L mod 256 = 204 and L ÷ 256 = 4.
   - offset = 204 + 1 × 256 + 7 × 2048 + 4 × 32768 = **145868 (0x239CC)**.

**2D_TILED_THIN1, E1, slice 0 unless given.**

| (x, y, slice) | thin micro mode | display micro mode |
|---|---|---|
| (0, 0, 0) | 0 (0x0) | 0 (0x0) |
| (1, 0, 0) | 4 (0x4) | 4 (0x4) |
| (0, 1, 0) | 8 (0x8) | 16 (0x10) |
| (8, 0, 0) | 256 (0x100) | 256 (0x100) |
| (0, 8, 0) | 16640 (0x4100) | 16640 (0x4100) |
| (13, 5, 0) | 460 (0x1CC) | 436 (0x1B4) |
| (100, 70, 0) | 70880 (0x114E0) | 70880 (0x114E0) |
| (255, 127, 0) | 127484 (0x1F1FC) | 127484 (0x1F1FC) |
| (13, 5, 1) | 145868 (0x239CC) | 145844 (0x239B4) |
| (13, 5, 2) | 291276 (0x471CC) | 291252 (0x471B4) |

**E1 with other element sizes, thin micro mode, 2D_TILED_THIN1.** The rest of the
configuration is unchanged. With E = 16, T1 = 1024 ≤ TS, so there is still no split.

| E | (13, 5, 0) | (100, 70, 0) |
|---|---|---|
| 1 | 307 (0x133) | 5304 (0x14B8) |
| 16 | 98608 (0x18130) | 365696 (0x59480) |

**3D_TILED_THIN1, E1, thin micro mode, (13, 5, slice).** The pipe rotates by 3 per slice;
bank sr = (3 × slice) ÷ 8.

| slice | 0 | 1 | 2 | 3 |
|---|---|---|---|---|
| offset | 460 (0x1CC) | 131788 (0x202CC) | 264140 (0x407CC) | 395468 (0x608CC) |

**2D_TILED_THICK, E1, thick micro mode (Th = 4, MTB = 1024).**

| (x, y, slice) | (13, 5, 0) | (13, 5, 1) | (13, 5, 4) | (100, 70, 5) |
|---|---|---|---|---|
| offset | 98572 (0x1810C) | 98604 (0x1812C) | 637196 (0x9B90C) | 896096 (0xDAC60) |

**PRT_TILED_THIN1, E1, thin micro mode.** Pipe and bank use coordinates wrapped to 128 × 64,
and there is no slice rotation.

| (x, y, slice) | (13, 5, 0) | (141, 5, 0) | (13, 69, 0) | (13, 5, 1) |
|---|---|---|---|---|
| offset | 460 (0x1CC) | 33228 (0x81CC) | 65996 (0x101CC) | 131532 (0x201CC) |

**Colour 8× MSAA with tile split, E1, thin micro mode, 2D_TILED_THIN1.**

- MTB = 2048 > TS = 1024, so SPT = 2.
- Samples 0–3 land in tile-split slice 0 and samples 4–7 in tile-split slice 1, which also
  gets bank rotation tr2 = 9.

| (x, y, slice, sample) | (13, 5, 0, 0) | (13, 5, 0, 3) | (13, 5, 0, 4) | (13, 5, 0, 7) |
|---|---|---|---|---|
| offset | 460 (0x1CC) | 98764 (0x181CC) | 543180 (0x849CC) | 641484 (0x9C9CC) |

**Depth 4× MSAA, E1 with TS = 512, depth micro mode (interleaved samples), 2D_TILED_THIN1.**

- MTB = 1024 > 512, so SPT = 2.
- eo = 51 × 16 + 4 × sample = 816 + 4·sample. This gives tss = 1 and eo = 304 + 4·sample.

| sample | 0 | 1 | 2 | 3 |
|---|---|---|---|---|
| offset at (13, 5, 0) | 313648 (0x4C930) | 313652 (0x4C934) | 313656 (0x4C938) | 313660 (0x4C93C) |

**Swizzle, E1, thin micro mode, 2D_TILED_THIN1, pipe_swizzle = 3, bank_swizzle = 5** (a base
address whose bits 8–10 are 3 and bits 11–14 are 5).

| (x, y, slice) | (0, 0, 0) | (13, 5, 0) |
|---|---|---|
| offset | 11008 (0x2B00) | 10956 (0x2ACC) |

### 14.2 Configuration E2

- **Pipes and banks:** I = 256; PIPE_CONFIG 5 (P4_16x16), P = 4; B = 8; BW = 1; BH = 2;
  MA = 1.
- **Surface:** E = 2, TS = 512, pitch 128, height 128, 2D_TILED_THIN1, thin micro mode.
- **Derived:** MTW = 32, MTH = 128, MTB = 128, MCB = 256.

| (x, y, slice) | (0, 0, 0) | (13, 5, 0) | (40, 17, 0) | (127, 127, 0) |
|---|---|---|---|---|
| offset | 0 (0x0) | 358 (0x166) | 14084 (0x3704) | 31230 (0x79FE) |

### 14.3 Configuration E3 (the 8.6 step 3 term)

- **Pipes and banks:** I = 256; PIPE_CONFIG 7 (P4_32x32), P = 4; B = 8; BW = 1; BH = 1;
  MA = 2.
- **Surface:** E = 4, TS = 1024, pitch 256, height 64, 2D_TILED_THIN1, thin micro mode.
- **What it shows:** without the extra bank term, micro tiles 1 and 3 of a row would land on
  the same pipe and bank.

| (x, y, slice) | (8, 0, 0) | (16, 0, 0) | (40, 0, 0) |
|---|---|---|---|
| offset | 256 (0x100) | 1024 (0x400) | 512 (0x200) |

For (40, 0, 0) the step-3 term matters:
- t = 5. The pipe is 2 (bit 0 = 1⊕0⊕1 = 0, bit 1 = 1⊕0 = 1).
- bx = 1, so bank_eq = 1.
- With the term, bank bit 0 = 1 ⊕ t[1] ⊕ t[2] = 1 ⊕ 0 ⊕ 1 = 0, so bank = 0.
- offset = 2 × 256 = 512.
- Under the reference's OR reading (15.1) the bank would stay 1, giving 1536.

### 14.4 1D and linear examples

**1D_TILED_THIN1, pitch 64, height 16 (two slices).**

| E, micro mode | (1,0,0) | (0,1,0) | (3,5,0) | (13,5,0) | (63,15,0) | (13,5,1) |
|---|---|---|---|---|---|---|
| 1, display | 1 | 16 | 51 | 117 | 1023 | 1141 |
| 1, thin | 1 | 2 | 39 | 115 | 1023 | 1139 |
| 1, rotated | 16 | 1 | 29 | 117 | 1023 | 1141 |
| 4, display | 4 | 16 | 156 | 436 | 4092 | 4532 |
| 4, thin | 4 | 8 | 156 | 460 | 4092 | 4556 |
| 4, rotated | 16 | 4 | 116 | 436 | 4092 | 4532 |
| 16, display | 32 | 16 | 624 | 1712 | 16368 | 18096 |
| 16, thin | 16 | 32 | 624 | 1840 | 16368 | 18224 |

**1D_TILED_THICK, thick micro mode, E = 4, pitch 32, height 16.**

| (x, y, slice) | (1,0,0) | (0,0,1) | (3,5,2) | (13,5,6) |
|---|---|---|---|---|
| offset | 4 | 32 | 668 | 10124 |

**LINEAR_ALIGNED, E = 4, pitch 64, height 16, 2 slices.**

| (x, y, slice) | (0,0,0) | (5,3,0) | (63,15,1) |
|---|---|---|---|
| offset | 0 | 788 | 8188 |

## 15. Open questions and known source quirks

**15.1 Bank bit 0 for P4_32x32 and P8_32x64_32x32 with BW = 1.**
- *Where it disagrees:* the reference ORs (bank0 ⊕ t[1] ⊕ t[2]) into the bank instead of
  replacing bit 0. That makes bit 0 equal to bank0 OR (t[1] ⊕ t[2]).
- *What testing showed:* with the OR, the layout is not one-to-one (micro tiles collide)
  for every bank count tested. With replacement (8.6 step 3) and BW = 1, it is one-to-one
  for every MA ≥ 2 tested (B = 2–16, BH = 1 or 2). With MA = 1 it still collides in some cases:
  B = 2 or 4, or B = 16 with BH = 2. The reference also asserts MA > 1 for these
  configurations, hence section 7 rule 6.
- *What the spec does:* it uses replacement.
- *Still open:* hardware confirmation.
- *Related:* the reference's own equation generator refuses this case, so it gives no second
  opinion.

**15.2 P8_16x16_8x16 has only two pipe bits.**
- *Where it disagrees:* the reference gives this 8-pipe configuration equations for pipe
  bits 0 and 1 only. Bit 2 is always 0, so only 4 of the 8 pipes are used and the layout is not
  one-to-one.
- *Likely cause:* a missing equation in the source.
- *Practical impact:* avoid relying on this configuration. If the PS4 table uses PIPE_CONFIG 8,
  the third pipe bit must be found some other way, for example from captured GPU output.

**15.3 BW > 1 with P4_32x32 or P8_32x64_32x32.**
- *Problem:* these combinations are not one-to-one under any variant tested.
- *Assumption:* a valid table never uses them (section 7 rule 6).

**15.4 Swizzle semantics.**
- *What is known:* section 10 follows the reference. The swizzle is taken from base address
  bits [log2 I, log2 I + q + b). In the address, the swizzle is first added to the rotation,
  and the sum is then XORed into the pipe/bank.
- *Open:*
  - whether the GFX7 hardware treats the base address's swizzle bits that way, as opposed to
    simple addition of the base;
  - whether PS4 software ever uses a non-zero swizzle.
- *Workaround:* when the base is aligned to BA with zero swizzle bits, both readings agree.

**15.5 Bank parameter adjustment.**
- *What the reference does:* when computing alignment, it silently corrects bank
  parameters that break section 7:
  - BH is raised to the rule-3 multiple;
  - MA is raised to the rule-4 multiple;
  - BW, then BH, is halved until rule 5 holds. After BW is halved, MA is re-aligned to rule 4
    (single-sample surfaces only). BH is never halved below the rule-3 multiple. Depth buffers
    of 8 bytes or more skip the BH halving.
- *What the hardware does:* it reads the registers as programmed.
- *What the spec assumes:* the PS4's tables satisfy section 7, so these adjustments never fire.
- *If one fires:* trust the register values and flag the surface.

**15.6 3D bank rotation rounding.** The 3D bank rotation multiplies before dividing:
(max(1, P÷2−1) × (slice÷Th)) ÷ P. It is defined that way in the address function. The
informative per-slice swizzle rule of section 10 rounds the same way. Confirm against
hardware.

**15.7 Mip chains, cube maps and PS4 padding policy.** Out of scope:
- *Placement:* where each mip level and each cube face starts.
- *Pow2 padding:* the T# "pow2pad" bit, which pads to power-of-two dimensions.
- *Cube slice count:* cube maps may round their slice count up to a power of two.
- *Pitch reuse:* how PS4 libraries choose pitch for levels > 0. Whenever a base-level pitch is
  supplied, the reference derives each level's width from it, as max(1, base pitch ÷ 2^level).
  It does this whether or not pow2 padding is on.
- *What is still needed:* PS4 documentation or captured layouts.

**15.8 T# fields.**
- *Field positions:* the ISA document gives:
  - base address bits 39:0, in 256-byte units;
  - tiling index bits 120:116;
  - pitch bits 154:141, "in texel units";
  - pow2pad bit 121.
- *Open:* whether width, height and pitch are stored minus one.
- *Stale description:* the document's description of what the tiling index looks up (bank
  width/height, num_banks, tile split, macro aspect, micro tile mode, array mode) describes
  the previous generation. On GFX7 the bank parameters come from the macro tile mode table
  (section 3.3).

**15.9 PS4 register values.**
- *Unknown:* GB_ADDR_CONFIG (I and R), all 32 GB_TILE_MODE values and all 16
  GB_MACROTILE_MODE values on PS4.
- *How to obtain them:* from PS4 documentation, the system software's register writes or
  captured surfaces.
- *Not to do:* guess them.

**15.10 Bank interleave.**
- *Register:* GB_ADDR_CONFIG has a BANK_INTERLEAVE_SIZE field.
- *Reference:* for GFX6/GFX7 it fixes bank interleave at 1 and never reads the field.
- *Spec:* it does the same.
- *If the PS4 programs a non-zero value,* the effect is unknown.

**15.11 PRT modes and per-slice rotation.**
- *Reference behaviour:* in its address function, none of the PRT modes gets the per-slice
  bank rotation of their non-PRT counterparts. PRT_2D_THIN1 and PRT_3D_THIN1 still get the
  tile-split rotation. Its separate per-slice swizzle helper does rotate PRT_2D and PRT_3D
  modes.
- *Remapping when sizing a surface:* the reference treats PRT_2D_* and PRT_3D_* as
  unsupported on GFX7 and replaces them with PRT_TILED_* (section 12). Whether the GFX7
  hardware implements ARRAY_MODE 6, 10, 11 and 15 at all is therefore doubtful.
- *Spec:* it follows the address function.
- *Still open:* confirming against hardware, if PRT surfaces turn up on PS4.

**15.12 Display pitch minimum.** The global minimum pitch alignment for scan-out surfaces
(11.4) is a system parameter. The PS4 video-out library's own pitch requirements are not
covered here.

**15.13 E = 16 with display or rotated modes.**
- *Rotated:* table 5.4 has no E = 16 row, so treat that combination as invalid.
- *Display:* table 5.2's E = 16 row is given as the reference defines it, but the reference
  forbids using it. Use it only if a PS4 table actually pairs display mode with 16-byte
  elements, and then confirm it.
