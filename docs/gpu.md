# GPU (libSceGnmDriver) design

PS4 titles drive the GPU through command buffers in AMD's PM4 packet format. Most `sceGnm*`
calls only write packets into a buffer the title owns; `sceGnmSubmit*` and `sceGnmDingDong`
hand buffers to the GPU. libSceGnmDriver therefore has a GPU back end (`src/gpu.*`) that reads
those packets and carries out their effects, and translates what they draw into Vulkan.

This is a GPU driver back end, not CPU emulation: guest x86-64 code still runs natively.

## Sources

Packet formats, opcodes, register offsets and shader instruction encodings come from AMD's
public GCN documentation (programming guides, register references, ISA manuals) and the
register / packet definitions AMD publishes in the Linux kernel's amdgpu headers (for GFX7:
`cikd.h`, `gfx_7_2_d.h`). Facts only: no code is taken from other drivers or emulators
(AGENTS.md §1).

Shader instruction encodings come from AMD's "Sea Islands Series Instruction Set Architecture"
(2013, chapter 13 "Microcode Formats"); its opcode tables are in
`libs/libSceGnmDriver/data/gcn_opcodes.csv`, from which `tools/gcn_opcodes.py` generates the
decoder's name table. Texture and render-target tiling comes from a clean-room specification
(`docs/gpu/tiling.md`, written by a separate session that reads AMD's addrlib, like the ATRAC9
specification); implementation sessions read only that document.

## Model

- **Addresses.** CPU and GPU share one address space on the PS4 and relinked titles keep their
  guest addresses, so a GPU address is a host pointer.
- **Queues.** Each hardware queue (the graphics ring, every mapped compute ring) is a thread
  that runs its work in submission order, like a GPU consuming a ring asynchronously.
- **Interrupts.** A packet that asks for an end-of-pipe interrupt raises its queue's source
  (compute pipe *p*: event id *p*; graphics end of pipe: 0x40) after its memory write. Listeners
  registered with `sceGnmAddEqEvent` hear it; with none, as on the hardware, nothing happens.
- **Failures.** An unknown or unsupported packet throws; on a queue thread that aborts the
  process with `[ps4] FATAL: GPU queue ...` (tests make it non-fatal and read it back).
- **Shaders** (stage G3) are translated from GCN to SPIR-V when first used and cached, because
  most titles load shaders from data files at run time rather than from the executable.
- **Memory for Vulkan** (stage G3): import guest memory directly where the device allows it
  (`VK_EXT_external_memory_host`), copying only as a fallback.

## Shader programs

`src/shaders.cpp` finds the program each draw and dispatch binds (the stage's PGM_LO/PGM_HI
registers hold its address >> 8), measures it up to S_ENDPGM and keeps a copy and hash: the
cache stage G3 translates into. `PS4RL_DUMP_SHADERS=<dir>` writes every new program to disk;
`ps4rl_gcn_dis` (tools/gcn_dis.cpp) disassembles such dumps (keep them out of the repository).
`include/ps4/gcn.h` decodes programs: every program of the test title (299) decodes.

Facts the ISA document gets wrong, settled by titles' shaders:

- **MTBUF** is encoded with leading bits `111010`; the document's MTBUF table repeats MIMG's
  `111100`. A vertex fetch of the test title, decoded with `111010`, is a
  TBUFFER_LOAD_FORMAT_XYZW of format 32_32_32_32 / FLOAT with IDXEN, as expected.
- **MUBUF opcodes** are bits [24:18]; the document's table says [15:8], which overlaps the
  offset and flag bits. With [24:18] every MUBUF instruction of the test title is a valid load,
  store or atomic.
- The VOP3 source fields are 9 bits each: SRC0 [40:32], SRC1 [49:41], SRC2 [58:50],
  OMOD [60:59], NEG [63:61].
- **V_SIN_F32 / V_COS_F32 take turns, not radians**: the document says `sin(S0.f)`, but every
  use in the test title first multiplies the angle by 0x3E22F983 (1/(2π)) and takes V_FRACT,
  so the hardware computes sin(S0 · 2π).

Every PS4 program seen so far starts with `s_mov_b32 vcc_hi, <n>` (vertex shaders also with
`s_mov_b32 m0, <hash>` and `s_ttracedata`): markers the toolchain inserts; the translator can
treat them as ordinary instructions.

## Shader translation

`include/ps4/gcn_translate.h` turns a decoded program into SPIR-V 1.3 for Vulkan 1.1:

- **Lanes and registers.** One GCN lane is one invocation; every scalar and vector register the
  program uses is a Private `uint` variable (values are bit patterns; float instructions bitcast).
- **Constants.** A uniform block at set 0, binding 0 holds the 16 user-data SGPRs
  (SPI_SHADER_USER_DATA_*, copied into s0–s15 on entry) followed by the words of every table
  load.
- **Descriptor tables.** Each scalar register's draw-time source is tracked: user data, or a word
  of an `S_LOAD_DWORD*` through a pointer whose own source is known (tables of pointers work).
  Such loads become recipes (`Translation::loads`) that the draw evaluates from guest memory
  (`evaluate_loads`) and passes in the constants block (496 words). A load of words an earlier
  load through the same pointer already read reuses its slots: compilers reload descriptors (the
  test title's light culling loads one V# seven times). A byte offset in an SGPR (rather than
  an immediate) is added at draw time when its own source is known; offset code 255 is a 32-bit
  literal byte offset in the next dword (Sea Islands; Bloodborne's character preview). Registers the shader computes have no source; a descriptor,
  pointer or table offset built from them throws. Two more sources count as known: a dword an
  S_BUFFER_LOAD read at a constant offset through a known V# (made a table load when a pointer or
  descriptor needs it - Bloodborne loads pointers from constant buffers), and a scalar spilled to
  a VGPR lane (V_WRITELANE_B32 with a constant lane) and read back with V_READLANE_B32. A table read at an
  offset the shader computes (a loop index over a light list, the workgroup id) is read at run
  time instead: the memory from its pointer on (1 MiB, `kTableWindowBytes`) is bound as a buffer
  through a V# the translator makes up (`DwordSource::Kind::Constant` words), with the address
  truncated to a dword as the hardware does. With
  branches, a block starts with the sources all the blocks branching or falling into it agree on
  (a register they disagree on has none; a loop's back edge is not merged in).
- **Resources.** Each V# / T# / S# becomes a binding of set 0 (storage buffer, sampled image,
  sampler) described by the sources of its words; the draw binds what the descriptor names.
  Buffer addresses are computed in the shader relative to the bound V# base, with the stride read
  from the descriptor (V#: base [47:0], stride [61:48]; address = base + soffset + offset +
  voffset + stride × index, ISA §8.1). GPU addresses are 40 bits: titles leave other values in
  base bits 47:40 (the test title writes its tile light lists through 0x7002_edc12000 and reads
  them at 0x2_edc12000), so the renderer uses bits 39:0 of V# and T# bases (`buffer_base`,
  `image_base`); a T# with unit bit 39 set otherwise forked its HDR target into a second image. A T# whose type is not an image (0..7,
  a slot left stale for that path) reads zeros and drops stores, as on the GPU.
- **Specializations.** Static descriptor fields the shader's code depends on are read at
  translation time and recorded: V# word 3 of format loads (dst_sel [11:0], nfmt [14:12], dfmt
  [18:15]) and T# word 3 (dst_sel, type [31:28]; only 2D = 9 so far). A cached translation is
  reused for a draw only when they still hold (`matches`).
- **Fetch shaders.** PS4 vertex shaders begin with `S_SWAPPC_B64 s[0:1], s[0:1]`, calling a fetch
  program (address in user data) that loads the vertex attributes and returns with
  `S_SETPC_B64`. The draw decodes it and the translator inlines it; the cache key holds both.
- **Inputs / outputs.** Vertex shaders: v0 = vertex index, v3 = instance index (71 of the test
  title's vertex programs load each copy's transform from a buffer by it; without it every
  instance of a model was drawn on top of the first, so tanks, cranes, fences and trees were
  missing), `exp pos0` = Position, `exp paramN` =
  location N. Pixel shaders: V_INTERP of attribute N reads the location SPI_PS_INPUT_CNTL_N's
  OFFSET [4:0] names - or, with OFFSET bit 5, no vertex output at all: the attribute is then the
  constant DEFAULT_VAL [9:8] names ((0,0,0,0), (0,0,0,1), (1,1,1,0), (1,1,1,1)) and the shader
  has no input for it. The rasterizer's values are in v0 and up when the program starts, in
  SPI_PS_INPUT_ADDR bit order: barycentrics (bits 0-2 and 4-6, two registers each; 3, the pull
  model, three), line stipple (7), the pixel's position x, y, z, w as floats (8-11: FragCoord,
  w its reciprocal), front face (12: all ones or 0), ancillary (13), sample coverage (14) and
  the fixed-point position (15: x | y << 16). Position, facing and coverage are provided, the
  barycentrics not (V_INTERP reads interpolated inputs). Without them every shader that asks
  where its pixel is read 0: the test title's distance haze averaged one texel into a flat fog
  colour, its deferred decals painted flat rectangles and its depth-reconstructing passes lit
  nothing. `exp mrtN` = colour location N; a compressed export holds two registers of packed
  16-bit pairs, which are what the target's SPI_SHADER_COL_FORMAT nibble says: half floats
  (FP16_ABGR, 4, and the 32-bit formats), unsigned or signed normalized (UNORM16_ABGR 5,
  SNORM16_ABGR 6: the pairs V_CVT_PKNORM_U16 / _I16 make; the test title's G-buffer normals,
  which read as half floats were garbage and left the sun lighting nothing); integer pairs
  (7, 8) are refused.
- **Vertex formats narrower than a dword.** A V# base need not be dword-aligned (a 16-bit
  attribute two bytes into a dword of an interleaved vertex). The component's place in its dword
  is that of its byte in the bound buffer (the binding's offset word included), and read-only
  buffers copied to video memory are copied from the base itself, so dword loads from such a
  base do not straddle two words there. (Reading the wrong half gave the test title's characters
  a per-vertex occlusion of hundreds instead of 0..1, which its shaders multiply lighting by.)
- **Lane masks.** Programs without compares, branches or EXEC changes keep EXEC as "every lane"
  (copies, saves, restores and whole-quad mode of it). The others get real masks: a GCN wave is a
  Vulkan subgroup, EXEC starts as the ballot of the running invocations, compares
  (`V_CMP*`, also in VOP3) and carries (`V_ADD_I32`, `V_ADDC_U32`...) are ballots of their
  per-lane results in active lanes, a lane reads its own bit of a mask with
  `SubgroupLocalInvocationId` (`V_CNDMASK_B32`, carry-in), and vector writes and outputs only
  change in active lanes. Mask ALU (`S_*_B64`, the `S_*_SAVEEXEC_B64` family, `S_WQM_B64`) runs on
  the uniform mask words. A pixel whose lane is off at its valid-mask export is discarded
  (`OpKill`). Needs subgroup ballot and shuffle in vertex and fragment shaders (Vulkan 1.1).
- **Branches.** Scalar branches are uniform across the wave. Programs with branches become basic
  blocks run by a dispatch loop (`loop { switch (pc) { ... } }`), structured for any branch
  pattern; recognising if / loop shapes is a later optimisation. A program ends at the
  S_ENDPGM no earlier branch jumps past (`decode_program`, and the shader registry).
- **Unfused arithmetic in vertex shaders.** V_MAD_F32 / V_MAC_F32 round the product before the
  add (V_FMA_F32 is the fused one). Titles compute the same position in several programs and
  rely on bit-identical results: the test title draws its characters into depth first with a
  short skinning shader, then draws their clothes into the G-buffer with a longer one (it
  pushes cloth out of the body) testing GREATER_EQUAL against that depth. Left free, the host
  compiler fused multiply-adds differently in the two pipelines (straight-line code in one,
  the branch dispatch loop in the other), the last bits differed, and the clothes lost the
  depth test in scattered patches that showed last frame's G-buffer (bright splats on the
  vest and jeans). Vertex shaders are therefore emitted with every float add, subtract,
  multiply and divide decorated `NoContraction`, and `Position` is `Invariant`. Pixel and
  compute shaders keep the driver's freedom (their results are not compared bit for bit).
- **Vertex formats.** Typed loads convert 8/16/32-bit components and the packed 2_10_10_10.
  NFMT 6 ("snorm_ogl") is OpenGL's legacy signed-normalized mapping (2c + 1) / (2^b − 1); the
  test title stores 16-bit positions that way. 2_10_10_10 is taken as X [9:0], Y [19:10],
  Z [29:20], W [31:30] (AMD names list components from the most significant bit); 10_10_10_2 is
  not translated until a title shows its order.

Everything else throws `... is not translated yet`, so a draw that needs it is skipped loudly.

**At draw time** (`src/draw_shaders.cpp`) every draw's vertex shader (with its fetch shader) and
pixel shader are translated or found in the cache, from the draw's registers (USER_SGPR count in
SPI_SHADER_PGM_RSRC2 [5:1], user data, SPI_PS_INPUT_CNTL) and guest memory. Guest reads are
guarded with VirtualQuery, whose answers are cached for a second because the call takes tens of
milliseconds in a relinked title's address space. With `PS4RL_STATS=1` the stats line reports the
share of draws whose shaders are ready, the cost per draw, and the reasons blocking most draws.

Test title, main loop (about 10,000 draws a frame): shaders ready for 92.7 % of draws, about 9 µs
of preparation per draw (debug build); all 742 translations made in a 40-second run pass
`spirv-val` (`PS4RL_DUMP_SPIRV=<dir>` writes them). What blocks the rest, by draws blocked: image
instructions (IMAGE_SAMPLE on 1D images, IMAGE_LOAD_MIP, IMAGE_SAMPLE_C_LZ, IMAGE_GATHER4_*) and
the cube-map helpers (V_CUBE*). Offline, `ps4rl_gcn_dis --translate --spv <dir>` translates dumped programs that need no
draw-time values; every translated program passes `spirv-val`.

**SMRD offsets.** S_LOAD_* / S_BUFFER_LOAD_* take an 8-bit immediate offset in dwords (IMM set),
an SGPR holding a byte offset (IMM clear), or, on Sea Islands (the PS4's GPU generation), OFFSET
255 with IMM clear: a 32-bit literal follows the instruction and counts **dwords**, like the
immediate. (LLVM's AMDGPU backend encodes it so for CI - `getSMRDEncodedLiteralOffset32`, dword
units on SI/CI, bytes from VI on.) Bloodborne's post-processing reads its constants that way
(`s_buffer_load_dword s32, s[28:31], 0x2f2`: not even dword-aligned as bytes); read as bytes,
every pass of its downsample chain scaled the picture by a wrong constant and the world was black.

**Target slices and cubes.** A draw into slice n of an array or cube colour target
(CB_COLORn_VIEW.SLICE_START) writes the surface n slices on, each CB_COLORn_SLICE.TILE_MAX + 1
tiles of 8x8 (`color_slice_address`, gnm_raster.h); the renderer keeps it as a target of its own
at that address. A shader that samples the first face's address as a cube gets the six faces
copied into one cube-compatible image, again whenever a face was drawn since (Bloodborne's
point-light shadow cubes, 256x256 16_16 float, were stand-ins before; stats: "cubes assembled").

**Vertex formats.** 32-bit normalized and scaled buffer data converts the whole dword; 8- and
10-bit fields with number format FLOAT (no valid pair in the ISA's buffer formats, but Bloodborne's
skinned meshes name them) read as UNORM, with an audit line.

**Tessellation.** A draw with VGT_SHADER_STAGES_EN = LS + HS + a domain shader in the VS stage
(0x45) is drawn with Vulkan's tessellator; LS and HS run as they are, their LDS emulated by a
buffer (no pattern matching of the compiler's LDS addressing):

- *LS* and *HS* are translated as compute shaders (`TranslateOptions::tess` Local / Hull): one
  workgroup per HS threadgroup of VGT_LS_HS_CONFIG.NUM_PATCHES patches, an invocation per input
  control point (LS: v0 its vertex index, from the draw's indices, v1 its place in the
  threadgroup, v2 / v3 the instance, 0) or per output control point (HS: v0 the patch id, v1
  the patch's place [7:0] and the control point [12:8]; after the user SGPRs, the tess factor
  offset). Their LDS is the threadgroup's slice of a storage buffer, RSRC2_LS.LDS_SIZE x 512
  bytes each. The HS's stores whose offset register is the tess factor SGPR go to the draw's
  factor buffer, patch p's factors at p x 4 x factors_per_patch bytes (2 isoline, 4 triangle,
  6 quad; no control word), not to the title's ring.
- The draw records both as dispatches (renderer `tess_prepass`), then draws the patches
  (patches x HS_NUM_INPUT_CP vertices, a patch list) with a pass-through vertex shader, a
  generated control shader (`gcn::tess_control_shader`: the factors read back, clamped to
  VGT_HOS_MIN / MAX_TESS_LEVEL unless they cull the patch) and the domain shader as a
  tessellation evaluation shader (kind Vertex, tess Domain: v0 / v1 the domain point, v2 the
  patch's place in its threadgroup, v3 the patch id; its LDS reads read the buffer). Domain,
  spacing and winding come from VGT_TF_PARAM.
- Not modelled: off-chip HS outputs (OC_LDS_EN), geometry shaders after the domain shader,
  indirect tessellated draws. `PS4RL_TRACE_TESS=1` logs each LS / HS / domain shader
  combination once with its registers (with `PS4RL_DUMP_SHADERS`, their programs as ls_ / hs_
  / vs_<hash>.bin). Bloodborne's clinic (its floors, walls, the table) is drawn so: one control
  point a patch, quad domain, factors 3 / 1.

**Fill programs.** A compute program that stores one value, loaded from a buffer, to every
element of another (`Translation::BufferFill`, found by evaluating the program's registers as
`kt * thread + kg * group + c` or a loaded component: each group must cover its block of
elements exactly once) is dispatched as a memory fill when the value is readable now and the
element is one repeated dword; a colour target at that memory takes the filled bytes (copied
from the memory: a uniform fill does not depend on the tiling). Bloodborne clears render
targets and HTILE so; the shader was 95 % of its GPU time (1.5 s of 1.53 s over three
replayed frames, 76 ms after). `PS4RL_GPU_PROFILE=1` prints the per-program GPU time at the
end of a replay.

**Copy programs.** A compute program that only copies dwords from one buffer to another
(`Translation::BufferCopy`: `dst[i] = src[i]`, i = group x * threads + thread x, below dst's
records) is dispatched as a buffer copy. A render or depth target the source memory holds (the
copy covers its surface) is copied as an image to a target at the destination: targets live in
images, not in memory, so the shader's copy carried nothing a later sampler of the destination
would see. Bloodborne copies its scene, depth and history targets so every frame (the shader
was also its most expensive dispatch). `PS4RL_TRACE_FRAME` lists each copy with its addresses.

## Rendering

`src/renderer.cpp` turns draws whose shaders translated into Vulkan draws, on the renderer's own
Vulkan device (`src/vk_device.cpp`; `PS4RL_VK_VALIDATION=1` enables the Khronos validation layer).
First version:

- **Render targets** live on the GPU as Vulkan images keyed by guest address (CB_COLORn_BASE),
  sized by CB_COLORn_PITCH / SLICE: up to eight per draw (CB_TARGET_MASK), formats 8, 16, 8_8, 32,
  16_16, 2_10_10_10, 8_8_8_8, 32_32, 16_16_16_16, 32_32_32_32 with their number types. Images hold
  **memory component order**: a pixel shader exporting to a SWAP_ALT target writes (z, y, x, w)
  (TranslateOptions::mrt_swap, part of the translation key), so a later texture read sees the
  bytes the PS4 would have, and its T# channel select does the rest. The display read-back swaps
  by VideoOut's pixel format (A8R8G8B8 is stored B G R A).
- **Depth**: DB_Z_INFO / DB_Z_WRITE_BASE / DB_DEPTH_SIZE give a depth image (Z_16 as D16,
  Z_24 and Z_32_FLOAT as D32 float); DB_DEPTH_CONTROL sets test, write and compare (CompareFrag
  has VkCompareOp's numbering). A draw with DB_RENDER_CONTROL.DEPTH_CLEAR_ENABLE clears depth to
  DB_DEPTH_CLEAR. Depth targets can be sampled (shadow maps). Stencil is ignored (said once).
- **Pipelines** per (vertex translation, pixel translation, topology, attachments, blend, write
  mask and number type per target, depth control); draws without a pixel shader are depth only.
  The vertex shader's bindings are set 0 and the pixel shader's set 1. Viewport from
  PA_CL_VPORT_* (offset ± scale; a negative height keeps the PS4's Y flip); scissor = the target.
  Quad lists become triangle lists through a generated index buffer.
- **Rasteriser state** (`ps4/gnm_raster.h`): PA_SU_SC_MODE_CNTL CULL_FRONT / CULL_BACK and FACE
  (0: counter-clockwise front faces) cull triangles and quads - faces are told apart in window
  coordinates, the same here as on the GPU since the viewport is the title's; rectangles are
  never culled. POLY_OFFSET_FRONT / BACK_ENABLE apply PA_SU_POLY_OFFSET_*: slope factor SCALE /
  16, constant OFFSET in steps of the depth buffer's resolution (PA_SU_POLY_OFFSET_DB_FMT_CNTL:
  minus its bits, float flag) converted to the host format's steps, CLAMP where the GPU has
  depthBiasClamp. Vulkan has one bias for both faces: the front face's serves unless only back
  faces are drawn or offset. Not yet: polygon modes (lines, points), PROVOKING_VTX_LAST.
- **One image per target, shared by its views.** Draws address a target's padded surface (CB /
  DB pitch and tile-aligned rows: 1920 x 1088, or 2048 x 1152, for a 1920 x 1080 image); shaders
  sample, load and store through T#s that say the image's own extent, which is what normalized
  coordinates span. The image is made as large as the surface and takes the first such T#'s
  extent (contents kept) when the difference is padding - a much smaller T# is a corner of the
  surface and leaves it alone. A compute shader's IMAGE_STORE and the draws that follow then
  write the same image: before, each saw "another target at this address" and replaced the
  other's, so the test title's lighting pass (a compute shader storing through a 1920 x 1080 T#
  into the 1920 x 1088 target its draws render) lost its whole result every frame.
- **Resources**: the constants block per stage; the memory each V# names, copied into an upload
  ring per submission (de-duplicated) until guest memory is imported directly
  (VK_EXT_external_memory_host); index data likewise. Images: a T# whose base is a render target
  drawn here samples that image (render to texture); a linear T# (tiling index 8, e.g. video
  frames our decoder writes) is uploaded row by row by its pitch, once per submission; a 1D-thin
  T# (tiling index 13) is untiled on the CPU with `include/ps4/gcn_tiling.h` (written from
  docs/gpu/tiling.md only) and kept; a sample of 64 words of its memory, checked once per
  submission, re-reads it when the title streams another texture into the same memory. **Mip levels**: a 2D 1D-tiled
  texture whose sides are powers of two is uploaded with every level its T# names (LAST_LEVEL),
  each level a 1D-tiled surface of its own, padded to whole micro tiles and following the one
  before (`gcn::tiling::mip_chain_1d`; found from the test title's textures, whose allocation
  spacing it also matches - the tiling specification leaves mip placement open). Nearly all of
  the title's material textures have full chains; with level 0 alone every minified surface
  aliased and shimmered in motion. Arrays, cubes and other sizes still load level 0 only (their
  placement is not known), and S# MIP_FILTER none samples the base level. A texture in a layout not read yet
  (the macro-tiled indices) is rendered when its memory is one element repeated: tiling only
  moves elements, so it is that element everywhere whatever the layout (`gcn::tiling::uniform`;
  looked at when the sample of its memory changes). The test title samples a zeroed 4-slice R8
  array nothing ever fills; the magenta stand-in read 1 there.
  Textures may hold 40% of the largest device-local heap (`PS4RL_TEXTURE_BUDGET_MB` overrides)
  and images 3/4 of the driver's allocation limit; past either, the least recently bound
  textures are freed (after the submissions that used them finish). A render or depth target
  that changes shape at the same address replaces its image. Formats: 8, 16, 8_8, 32, 16_16, 8_8_8_8, 32_32,
  16_16_16_16, 32_32_32_32 and BC1-BC7 (data formats 35-41; ISA table 8.13 lists 35-39), with the number
  formats that exist for them. Other images bind a magenta placeholder.
- **PS4 tile indices.** Index 8 is linear aligned and 13 is 1D thin with the thin micro tile
  order, as in AMD's usual GFX7 table (spec section 12). Shown by the test title's data: its
  video frames (written linearly by our decoder) carry index 8, and a 1024x1024 BC1 texture
  with index 13 decodes to a clean image with the spec's 1D address function and to stripes
  when read linearly. 2D indices (10, 14) need the PS4's pipe and bank configuration, still
  open (spec 15.9). `PS4RL_DUMP_TEXTURES=<dir>` writes the raw memory of placeholder textures
  for such studies.
- **Image views and samplers**: the T# type picks the view (1D, 2D, 3D, cube, 1D / 2D arrays);
  layered textures upload every slice or face (level 0). Cube sampling takes the (s, t, face)
  that V_CUBESC / V_CUBETC / V_CUBEID produce (s and t in [1, 2]) back to a direction.
  Samplers are made from the S# (address modes, filters, anisotropy, LOD range and bias, border
  type). MAX_ANISO_RATIO counts when a filter is an anisotropic one (`gnm::sampler_anisotropy`).
  By default the title's own filtering is used (2 to 4-fold in the test title's material
  samplers); `PS4RL_ANISOTROPY=<n>` filters mip-mapped linearly minified textures with at
  least n-fold anisotropy, an enhancement over the console. `PS4RL_TRACE_SAMPLERS=1` prints each sampler state once;
  the `PS4RL_STATS` texture lines say how many textures have all the levels their descriptors
  name read (test title's docks: 1349 of 1361 with several; none starts past level 0; all
  1D-tiled) - its textures are shown as the title supplies them. S# FORCE_DEGAMMA (word 0 bit 20) decodes sRGB to linear in the shader for T# data
  formats with an sRGB form (8, 8_8, 8_8_8_8, BC1-3, BC7; red, green and blue): the test title
  keeps sRGB colour in 8-bit UNORM targets, decodes on every read and encodes on every write, so
  without it each post pass encoded again (washed-out, banded darks). Depth compares (IMAGE_*_C)
  run in the shader: the red channel of the 2 x 2 footprint
  is gathered, compared by the S#'s DEPTH_COMPARE_FUNC and blended bilinearly (one texel for
  point filtering), since titles compare float colour targets, which Vulkan's Dref sampling
  cannot. Render targets are mutable-format, so a shader may read their bits as another
  component type (float as uint and back); render and depth targets are sampled through 2D or
  one-slice 2D-array views; anything else binds a 1x1 placeholder of the right view kind and
  component type (magenta; depth 1.0 for compares). Image loads out of range read 0.
- **Depth bounds**: DB_DEPTH_CONTROL.DEPTH_BOUNDS_ENABLE (bit 3) with DB_DEPTH_BOUNDS_MIN / _MAX
  (0xA008 / 0xA009, floats) discards pixels whose stored depth lies outside the range (the
  device's `depthBounds` feature; the bounds are dynamic state, clamped to [0, 1]). A draw
  that only bounds-tests still gets the depth target attached. The test title applies each
  shadow cascade to its screen-space shadow mask this way, so each cascade touches only its
  own depth slice; without the test every cascade overwrote the whole mask.
- **Found by the validation layer** (`PS4RL_VK_VALIDATION=1`; its messages go to stdout), after
  a start in about fifteen lost the device in the first seconds - none in forty since:
  framebuffers are keyed by which colour slots their views fill as well (the same views in
  other slots are another render pass, and a framebuffer made for one was used with the
  other); a new texture's mip levels are all moved to the layout they are sampled in, not
  just the first; and an image is only made in a combination the GPU has
  (`vkGetPhysicalDeviceImageFormatProperties`) - 1D block-compressed images are not one, and
  the test title's 256 x 1 BC1, BC4 and BC5 ramps are decoded on the CPU into 1D images of
  the plain format with the same channels (`ps4/gnm_bc1.h`). Other unsupported combinations
  bind a stand-in, with the reason in the statistics.
- **Z clipping**: PA_CL_CLIP_CNTL (0xA204) ZCLIP_NEAR_DISABLE (bit 26) or ZCLIP_FAR_DISABLE (bit
  27) draws with the device's `depthClamp` (`gnm::depth_clamp`): geometry beyond the plane is
  rasterized with its depth clamped instead of being clipped away. Vulkan turns both planes
  off together, so with one disabled, geometry beyond the other is drawn too, at that end of
  the depth range. The test title draws its shadow maps with far clipping off (0x9080000;
  scene passes 0x1080000), so casters between the sun and a cascade's volume still cast.
  Clipped instead, the cliffs and trees that keep its docks in shade dropped out of the maps
  by where each cascade's volume happened to start - sunlit patches that moved with the
  camera. DX_CLIP_SPACE_DEF (bit 19) clear (clip z from -w) is not modelled: said once, and
  clipped from 0. `PS4RL_TRACE_DRAWS` / `PS4RL_TRACE_FRAME` lines show the register (`clip`).
- **Scissors**: a draw is clipped to the intersection of PA_SC_SCREEN_SCISSOR, the window and
  generic scissors (moved by PA_SC_WINDOW_OFFSET unless their WINDOW_OFFSET_DISABLE bit is set)
  and, with PA_SC_MODE_CNTL_0 VPORT_SCISSOR_ENABLE, viewport 0's (`scissor_rect` in
  `ps4/gnm_raster.h`); a rectangle never programmed (bottom-right 0) is left out. The test
  title clips its scrolling menu lists this way; drawn to the whole target they ran over the
  panel's title and out of its frame.
- **Feedback**: a colour target the pixel shader does not export to is left out of the draw
  (the GPU does not write it). A draw sampling a target it writes samples the target itself
  where the device has VK_EXT_attachment_feedback_loop_layout (the pipeline is made with the
  feedback-loop flags; targets stay in the GENERAL layout, which VK_KHR_unified_image_layouts
  makes valid for it): the PS4's GPU reads the memory it writes, and a pixel reading its own
  texel sees what was there before. Without the extension, or with `PS4RL_FEEDBACK_COPIES=1`,
  it reads a copy taken before the draw (when the target changed since) - the test title's
  deferred decals read the G-buffer they write, which was 174 full-target copies a frame.
  Depth that is tested but not written is sampled in place.
  Stand-in bindings are counted by reason and address in the stats (`stand-in image`).
- **Doubles**: V_ADD/MUL/FMA/MIN/MAX/RCP/RSQ/SQRT_F64 and conversions between doubles and
  32-bit floats and integers are translated with the Float64 capability (shaderFloat64): a
  register pair, low dword first, holds the double's bits; inline constants are their double
  values and a literal is the high dword. The test title's exposure metering (a Gaussian-
  weighted log-luminance sum in doubles) was the last untranslated program; without it the
  exposure never adapted and every scene stayed dark.
- **Indirect draws**: DRAW_INDIRECT and DRAW_INDEX_INDIRECT read their arguments at the SET_BASE
  address + offset, in place, with vkCmdDraw(Indexed)Indirect (layouts match: vertex or index
  count, instance count, first vertex or index, [base vertex,] first instance); indexed ones
  bind INDEX_BASE's INDEX_BUFFER_SIZE indices. Indirect quad lists read their arguments on the
  CPU when those are in memory already and are split into triangles like direct ones. When
  work recorded but not finished still writes them (a compute pass counting particles),
  reading them would mean waiting for all of it - a fifth of the graphics thread's time in the
  test title - so a one-thread compute pass (`ps4/gnm_quads.h`) turns them into the arguments
  of an indexed draw instead: over a fixed index buffer (0 1 2 0 2 3 a quad), or over the
  title's INDEX_BUFFER_SIZE indices rearranged the same way; only an indexed list without that
  size still waits. Draws
  that ask for the base vertex / instance in user SGPRs (written by the GPU) are not rendered
  yet. The test title issues about 250 indirect draws a frame.
- **Depth sampled by a draw that writes it** (soft particles, fog volumes: depth tested and
  written while reading the depth drawn before) reads a copy of the depth aspect, taken when
  depth was written since the last copy, as colour targets do.
- **Draws without targets**: a draw with no colour or depth target whose pixel shader stores to
  memory (buffers, images, GDS counters: particle and bokeh generation) runs in a render pass
  without attachments, as large as its viewport; one that stores nothing has no effect and is
  not drawn.
- **Dual-source blending**: CB_BLEND0_CONTROL factors 15-18 (SRC1_COLOR, ONE_MINUS_SRC1_COLOR,
  SRC1_ALPHA, ONE_MINUS_SRC1_ALPHA) blend target 0 with a second colour the pixel shader exports
  to MRT 1; the translation (TranslateOptions::dual_source, part of its key) makes that export
  output location 0 index 1, and the device's dualSrcBlend feature is enabled. The test title
  composites its fog (scene x transmittance + in-scattering) this way.
- **Stencil**: a depth buffer with stencil (DB_STENCIL_INFO) is D32_SFLOAT_S8_UINT. The stencil
  test, its three ops per face (DB_STENCIL_CONTROL), reference and masks (DB_STENCILREFMASK(_BF),
  dynamic state) and stencil clears are applied; StencilOp's ONES and logic ops are approximated
  (said once). The stencil address maps to its depth image, so a sampled stencil reads through
  a stencil-aspect view (as uint).
- **Wave size**: GCN waves are 64 lanes. A compute group of at most 64 threads is one wave, and
  its code shares LDS without barriers and takes masks over 64 lanes; on a GPU with smaller
  subgroups (32 here) such groups run with the wave emulated (TranslateOptions::subgroup_size):
  lanes are LocalInvocationIndex, ballots and lane reads go through workgroup memory with
  barriers, and every LDS access is followed by a barrier. All lanes then take the same
  branches, so those barriers are uniform.
- **NaN rules**: GCN's float min / max ignore a NaN operand, its clamp turns NaN into 0 and its
  float-to-integer conversions give 0 for NaN and saturate; the translation uses NMin / NMax /
  NClamp and explicit checks, since titles rely on max(x, 0) to clean NaNs.
- **Diagnostics**: `PS4RL_VK_VALIDATION=1` enables the Khronos validation layer (Vulkan SDK) and
  prints its errors and warnings to stderr as `[ps4] VULKAN ...` lines (each message id up to 8
  times, 400 lines at most), after a line saying validation is on - so a log without such lines
  means none were raised; `2` adds information messages. `PS4RL_DUMP_TARGETS=<dir>` writes every render and depth target as PNG at flip
  `PS4RL_DUMP_TARGETS_AT` (900) - or, with `PS4RL_DUMP_TARGETS_BEFORE=<program hash>`, mid-frame:
  just before that program's `PS4RL_DUMP_TARGETS_AT`-th draw or dispatch (a G-buffer as the
  lighting pass reads it, before later passes reuse the target); with
  `PS4RL_DUMP_TARGETS_FRAMES=<n>-<m>`, before that program's first run in each of frames n to m,
  into `<dir>/f<frame>`, and `PS4RL_DUMP_TARGETS_ONLY=<address>` limits a dump to one target.
  `PS4RL_DUMP_TARGETS_RAW=1` also writes float and depth targets as raw 32-bit floats
  (`<name>.f32`), to read exact values (which cascade's depth range a pixel is in).
  `PS4RL_TRACE_WRITERS=<hex
  address>` names each program that writes that image, and `<first>..<end>` everything written
  in that address range - targets, stored images, buffer stores and command-processor writes;
  `PS4RL_SKIP_PROGRAMS=<hash,...>` leaves out draws running those programs.
  `PS4RL_SHADER_PROBE=<dwords>:<pc>:<mrt>:<a>,<b>,<c>` makes the pixel shader of that many dwords
  export VGPRs a, b and c, as they are before the instruction at dword `pc`, to colour target
  `mrt`: a register read out on screen or in a target dump.
  `PS4RL_SHADER_EXPORT=<program hash>:<pc>[/<pc>...]:<reg>[,<reg>...][:<step>]` records exact
  32-bit register values (v<n>, s<n>) of a pixel or vertex shader before each chosen instruction,
  with the lane's EXEC bit, for every step-th pixel (8) - or, in a vertex shader, every step-th
  vertex index - into a buffer of its own; layout in
  `gcn_translate.h` (kExportGridWidth). Once the program has run in `PS4RL_SHADER_EXPORT_FRAME`
  frames (60), the next frame that runs it is kept (past its first `PS4RL_SHADER_EXPORT_SKIP`
  runs): run k of it goes to
  `<PS4RL_SHADER_EXPORT_DIR>/export_run<k>.u32`. The instrumented program is slow (every pixel
  writes host-visible memory). Used to compare a shader's intermediate values with a CPU model,
  value by value: it showed inFAMOUS's second shadow cascade compares exactly as its atlas says. `PS4RL_DUMP_SHADERS=<dir>` also
  writes each fetch shader (`fetch_<vertex program hash>.bin`; append S_ENDPGM, 0xBF810000, to
  disassemble it).
  `PS4RL_TRACE_READERS=<hex address>` names each program that samples or loads the image there
  (with the T#'s formats). Together they find the pass that misdraws.
  `PS4RL_TRACE_REGS=<first>-<last>[:<from draw>]` (hex register indices) logs each packet
  writing those registers with its values and the draw count; `PS4RL_TRACE_NULL_UD=1` prints the
  last VS program / user-data writes at the first draws whose fetch-shader table pointer (s[2:3])
  is null, with the packets before that draw; `PS4RL_DUMP_DCB=<hex address>:<first>:<count>` prints those
  dwords of a buffer submitted from that address; `PS4RL_CHECK_PATCHED=1` reports draw command buffer dwords that were 0 when submitted
  and are set once the GPU is through (placeholders filled after submitting). A failing
  program's log line names it once each, a pixel shader's with the draw's colour formats and
  DB_SHADER_CONTROL, and an unreadable table with the draw's user data.
  `PS4RL_TRACE_PROGRAM=<hash>[,<hash>...]` lists what those programs are given: each image
  binding (address, extent, formats, tiling index, type, what was bound - a target, an uploaded
  texture or the reason for a stand-in; again when the outcome changes - and the first bytes of
  its memory, all 512 of a texture no larger than 8 x 8), each buffer (stride, records, formats
  and its first 96 dwords) and each sampler's four words. `PS4RL_TRACE_FRAME=<n>[-<m>]` lists frame n's (to m's) passes in order (stderr is
  buffered meanwhile; frames are numbered as frame dumps are): each run of draws with the
  same shaders and first colour target, with its draw count and render state, and each run of a
  compute program - the order to pick `PS4RL_DUMP_TARGETS_BEFORE` programs from.
  `PS4RL_DUMP_TARGETS_WHITE=<value>` shows four-channel float targets with that value as
  white, square-root encoded (`_sqrt<lo>..<hi>`): HDR lighting, whose peaks would otherwise
  leave the image black. Float targets are scaled from black to white over the range in their file name
  (`_range<lo>..<hi>`). Dumps are in memory order: a SWAP_ALT target (such as the
  display buffers) shows red and blue exchanged.
- **Buffer range checking is not done.** The GPU returns 0 for a load outside a buffer (index
  >= NUM_RECORDS, or the offset past the size without a stride) and drops such stores (ISA
  8.1.5.3); here they reach whatever memory lies beyond. Checking each access in the shader
  (OpArrayLength, the buffer being bound with its extent) was measured at 22 % of the test
  title's frame rate and changed nothing visible in it, so it was left out; robust buffer
  access in the device (VK_EXT_robustness2) is the way to add it.
- **Queues share one recorder.** The graphics queue and the compute queues record into one
  command buffer. A compute queue keeps the renderer for a whole batch of packets
  (`Renderer::hold`): between the graphics queue's draws each of its dispatches ended the
  render pass open there (the test title runs about 620 dispatches a frame). A dispatch is
  preceded by a barrier only when it depends on what was recorded since the last one: while
  that is dispatches only, their buffers (64 KiB pages of guest memory) and images are tracked,
  and a dispatch that neither reads nor writes what they wrote, nor writes what they read,
  goes without (`dispatches without a barrier` in the stats); draws, transfers, uploads and
  new images are not tracked and end the run.
- **Where the time goes** (test title, 2026-11): the title submits about 30 times a frame and
  spins on a GPU-written label after each, so a frame is the sum of what recording and the GPU
  take for each piece, with little overlap. With read-only buffers in video memory (below) the
  docks run at about 20 fps: GPU about 41 ms a frame, recording about 32 ms a frame (about
  5 us a draw; a fifth of it waiting while the compute queue's batches hold the renderer).
  Shaders' writes to guest memory are now the largest GPU cost: an experiment binding every
  written buffer to video-memory scratch (wrong pictures, timing only) cut dispatch time from
  2.65 s to 0.29 s per 5 s and GPU time by about half. They land in two allocations (the
  title's 4.4 GiB direct-memory mapping and a 512 MiB one). With those writes kept in video
  memory (GPU-written shadows, below) GPU time is 2.8 s per 5 s (was 3.8; dispatches 1.76 s,
  was 2.54 s - the largest skinning shader's 0.66 s is gone), but the frame rate stays at
  about 21 fps: recording (3.3 s per 5 s) is the limit now.
  Recording, profiled by line (`PS4RL_PROFILE=3`): ordered maps with tuple and vector keys
  (pipelines, layouts, textures, framebuffers, the shader translations, whose key vector was
  also built on the heap every draw) and the high-resolution clock in `guest_readable` were
  about a tenth; the video-memory copies' node-based hash map about another tenth. Now: hash
  maps, a coarse clock, an open-addressing table for the copies, a directly indexed page table
  for GPU-written pages (a hash map entry per 64 KiB page written had cost the compute queue a
  tenth of its recording), and retired objects freed from the front of their list only. 21 ->
  23.8 fps. Then the title turned out to wait for the GPU's labels at the end of long runs of
  draws that were submitted in one piece, so recording and GPU work ran one after the other:
  submitting every 512 draws lets the GPU start meanwhile (`kDrawsPerSubmission`; 150 and
  1000 were slower) - 25.9 fps at the docks. The graphics queue's thread now waits for the
  title about a sixth of the time; draws still wait about 0.55 s per 5 s for the renderer
  behind the compute queue's batches. Descriptor sets are no longer allocated for every
  stage of every draw: a submission slot keeps its sets by layout and writes them again when
  it comes round (later: one stock for all slots, see below). A kept texture's memory is
  sampled for changes every 16 submissions (later 64), not every one. Tried and
  dropped: watching textures' memory with the guest watch instead of sampling it - the
  device was lost (VK_ERROR_DEVICE_LOST) as soon as texture memory inside an imported range
  was made read-only, though buffers' pages there are watched the same way without harm; not
  understood. (A failure on the completion thread is now said before the process ends.)
  With `PS4RL_STATS`, the graphics queue's idle time is told apart ("queues idle": until the
  GPU finished, the title's own time after that, or with the GPU still busy): all of it was
  with the GPU still busy - about 3.4 s of GPU work per 5 s, 2.2 s of it some 600 small compute
  dispatches a frame (skinning jobs, 20-30 us each). Each job reads and stores two small
  records and reads a few small tables on pages the CPU rewrites every frame, which can be
  neither copied to video memory nor owned by a shadow: in place, in system memory.
  - Small read-only buffers (up to 4 KiB) on such pages are copied into the upload ring when
    bound (`ring_copies`; about 18000 a frame, most of them draws' constants): 23.5 -> 25.2 fps.
  - A barrier between two dispatches is now needed only when one reads what the other writes
    (`ShaderBinding::read`): the jobs all bind the same output pools for writing. It spared
    few (their records, read and written, share 64 KiB pages) and did not change GPU time -
    nor did recording no dispatch barriers at all, as an experiment: barriers are not the cost.
  - Letting shadows own pages too hot to watch cut the dispatches' GPU time by a third, but
    the pages went back and forth about 19 times a frame, each fetch waiting for the GPU:
    13 fps. Dropped.
  - Records: a written range of up to 4 KiB on pages that cannot be owned is written in the
    shadow all the same - the CPU copies its bytes in when it is bound (unless a job whose
    submission has not finished wrote it: then the shadow is current), and the range alone is
    copied back, with the others in one transfer, before the next command-processor write, a
    read of that page or the end of the submission (`record_span`, `flush_writebacks`). A
    larger range whose first or last page cannot be owned keeps that part as an "edge" the
    same way and its other pages owned: the title's second skinning pool shares its last
    64 KiB page with the first job records, so the whole pool had stayed in system memory,
    and the page it shares with the first pool went to guest memory and back every job
    (2.4 GB per 5 s of copies, gone). Which submissions have finished is polled exactly
    there (`poll_finished`): a title writes a record again as soon as the GPU's label says
    its job is done. 25.2 -> about 27.5 fps; GPU work 3.3 -> 2.2 s per 5 s (dispatches 1.26 s).
  The command processor is the limit again (recording 3.8 s per 5 s, 0.8 s of it waiting for
  the renderer behind the compute queue).
  - A range of shadow pages found Gpu and owned stays so until the guest watch's generation
    moves (`Shadow::verified`): every job and many draws bind the 12 MiB pool, and asked the
    guest watch about each of its 200 pages (a lock and a lookup). 27.5 -> 29 fps.
  - A stored image (IMAGE_STORE) taking an address from a target of another format parks that
    target and takes back the image stored to before, as draws do, instead of retiring and
    making images: the title uses one address as an 8-bit target and a 16-bit float storage
    image every frame - three full-size images and a copy a frame. 29 -> 31.5 fps.
  - Descriptor sets come from one stock for the renderer (`free_sets`: a submission's sets go
    back when its slot comes round) instead of one a slot, whose pools kept filling as each
    slot met other shaders every time round and were reset: allocation is gone from the
    profile. The clock readings around each draw (three, for the `PS4RL_STATS` times) are
    taken only with `PS4RL_STATS`, and a kept texture's memory is sampled every 64
    submissions. About 32 fps.
  - A draw sets only the graphics state that differs from the last one set in its command
    buffer (viewport, scissor, depth bias and bounds, the stencil values, pipeline and index
    buffer; `SetState`): a dozen driver calls a draw before. 32.5 -> 34.3 fps.
  - The locks every draw takes (the renderer's, the shader tables') are Windows slim locks
    (`ps4/fast_lock.h`); this toolchain's standard mutexes cost several times more unheld.
  - `prepare_stage` remembers each kind of stage's last lookup (`StageMemo`): the same
    program with the same key registers skips building, hashing and finding the key.
    34.6 -> 36.2 fps.
  - Tried and dropped: a small direct-mapped table in front of the buffer copies' hash table
    (no gain: as many cache misses).
  - The draw thread: a queue's command processor decodes packets and prepares each draw's
    shaders, then hands the draw (its decoded render state, prepared stages and call) to a
    thread that records it (`DrawQueue`, `Renderer::draw` / `draw_now`; `PS4RL_DRAW_THREAD=0`
    records on the processor's thread as before). Recording was three quarters of the
    processor's time and needs none of its other state. Order is kept: every other renderer
    call made by a thread that hands over draws first waits for them (`Renderer::settle`).
    36.2 -> 40.6 fps.
  - Remembered sets (`Impl::resolved`; `PS4RL_REMEMBER_BINDINGS=0` looks every stage up as
    before): a stage's descriptor set is kept by its translation and descriptor words and
    bound again as it is while nothing it rests on has changed (`Stamp`: the guest watch's
    generation, buffer copies dropped, shadow changes, images retired, new render targets),
    and for at most 256 submissions when it has textures (their contents are checked on a
    lookup), 4096 otherwise. The constants and the small buffers copied into the ring are
    written for every draw all the same: a draw's stages bind constants and buffers with
    dynamic offsets (`StageInfo::dynamic`, while the device allows a pipeline that many), so
    the remembered set binds the ring from its start and each one's place goes with the bind.
    Which of a stage's buffers get copied is learned and their addresses left out of the key
    (`gcn::buffer_word_without_base`): the title hands such memory out anew every frame, and
    with the address in the key nine in ten of these stages were never met again. Stages
    that store, sample a render target or a linear texture, or bind the GDS are looked up
    every time, and so are dispatches. Four stages in five are bound from memory at the
    docks. 40.5 -> 44.6 fps.
  - Tried on the way and dropped:
    - remembering the bindings only and writing a set with them for every draw: slower than
      looking them up (37 fps for 40): the key and the write cost what the lookups did;
    - handing the processor's dispatches, memory writes and after-GPU calls to the draw
      thread as tasks, answering its label waits from the writes still queued, recording a
      compute queue's batch in one short hold of the renderer at its end, and a lock that
      lets waiters go first: each removed a wait (the processor's 60% in `settle`, the draw
      thread's 19% behind compute batches) and none moved the frame rate (42 - 44 fps; the
      polite lock 40). The frame is held elsewhere: once a frame the graphics queue's
      WAIT_REG_MEM waits on a label of the title's own (two, alternating: the frame before
      has flipped), so a frame's recording starts only when the one before is through the
      GPU, which is busy two thirds of the time (dispatches more than draws).
    - recording past that wait and holding back what is submitted until it is met (the
      GPU's waits went from 100 ms in 5 s to 3): no gain (43.2 - 43.9 fps with, 43.5 - 44.1
      without). The wait is under a millisecond a frame at the docks, three frames in four
      find it met, and a second wait follows it at once. And it is not safe: while the level
      streamed in, 180 of about 5000 small buffers copied behind the wait had changed by the
      time it was met - the wait keeps the GPU from memory the title is still writing.
    - no barrier between dispatches at all (unsafe; to see what finer tracking than pages
      could win): 45.5 fps at most, and the dispatches' GPU time stays what it is (about
      10 us each, some 630 a frame).
  - Pipelines compiled ahead, side by side (`Impl::request_pipeline`, `request_compute`). A
    pipeline is compiled by the driver when it is made: from its cache in a fraction of a
    millisecond, the first time some 40 ms for a draw's and 300 ms for a dispatch's (seconds
    for the largest) - made where first needed, on the recording thread and with the renderer
    kept, a first playthrough stood still: the test title's first cutscene at 0.2 - 4 fps for
    two minutes, 1900 pipelines and 170 s of compiling one after the other.
    `PS4RL_COLD_SHADERS=1` plays that again (each module's generator word is the run's own,
    so the driver has cached none). Now:
    - a draw's pipeline is asked for when the command processor has decoded the draw,
      thousands of draws before it is recorded (its key is a function of the draw's state and
      shaders: `predict_key`, shared with `draw()`), and made by one of 16 threads; recording
      waits only for one not finished when its draw comes up;
    - a queue's scout (`GpuQueue::scout`, `CommandProcessor::scout_only`; `PS4RL_SCOUT=0`) reads
      the commands a title submits before the queue's own processor gets to them, following
      the registers only, and asks for the pipeline of every dispatch it finds; a dispatch
      whose pipeline is still being compiled waits for it without the renderer.
    The same cutscene, cold: 7 - 20 fps for forty seconds, then as from the cache (recording
    waited 10 s for pipelines in all, dispatches 27 s). What is left is the size of what is
    compiled: a compute shader's SPIR-V is 270 KB on average (a vertex shader's 100 KB), most
    of it the lane masks every compare and branch goes through and, where the GPU's subgroups
    are smaller than a wave, their emulation with shared memory and barriers.
  Where it stands at the docks (44 fps, 22 ms a frame): recording is one stream and nearly
  full - draws two thirds of the time (2.2 us each, 6600 a frame), a compute queue's batches
  a sixth, the processor's own dispatches and writes most of the rest - and the GPU is busy
  two thirds of the time with what is timed (draws 7 ms a frame, dispatches 8 ms). Taking a
  wait out of one side has moved nothing since: the other side takes up the slack.
  Next: less work a draw (sets for stages that sample render targets or read CPU-owned
  shadow pages; the key made while the draw is prepared), recording draws on more than one
  thread, fewer and larger dispatches.
- **Loops** are capped at 8192 blocks a lane, so a loop that cannot end (see Compute) does not
  hang the GPU. `PS4RL_DUMP_TEXTURES_ALL=1` (with `PS4RL_DUMP_TEXTURES`) also writes the raw memory of
  rendered textures of 256 texels and more that have a mip chain; the stats list the textures
  in use by size (what resolution the title streams in).
  `PS4RL_PROFILE=2` also samples every other thread (the title's own: where each runs, or -
  not unwound, guest code has no unwind data - the first address on its stack in an image
  here when it is in system code, `in`, with the commonest stack addresses of running samples,
  `up1`-`up3`), and `=3` lists the graphics threads' innermost addresses in this library
  (`site`) for `addr2line` (build with `-g`). The stats also give the time draws waited for
  the renderer and behind which entry point, render passes begun and target copies made.
  `PS4RL_PROFILE=1` samples the command processors' threads (graphics, compute
  queues, flip, fence completion) every millisecond and adds, per thread, the functions most
  samples were in - by their own samples, anywhere on the stack, and with the system calls
  each function of the GPU library makes counted as its own, with its callers - as
  `<module>+0x<offset>` (resolve with `nm` against the module's image base, `objdump -p`).
  `AUDIT` lines in the stats name what was drawn with although it makes little sense, or is
  only roughly right - to be looked at before it shows on screen. The translator notes them
  per program (`gcn::Translation::audits`): a depth compare on an image of several channels
  or with a sampler that never passes (an instruction misread: with the gather opcodes
  numbered as the ISA reference has them, the test title's motion blur shaders were listed
  here at once), a LOD clamp that is not applied, the carry out of a 64-bit add taken as 0.
  The renderer adds bindings of the same kind (`Impl::audit`: a depth compare bound to a
  colour target). The test title is left with two: `IMAGE_SAMPLE_C_LZ` on an RGBA8 image in
  one G-buffer shader (four taps: a threshold mask, as it seems, and translated as the GPU
  does it - the red channel compared), and the carry in five programs.
  The stats also say how many pipelines the driver was asked to make and how long that took
  (the longest one too): recording stands still while it compiles one. From its cache that
  is a fraction of a millisecond each (the test title: 1900 in 0.4 s over its first two
  minutes); the first time a shader is met it is tens of milliseconds or more, and a scene
  bringing a thousand new pipelines stalls for seconds - the 0.3 fps stretches of a first
  playthrough. And they name who held the renderer when a draw had to wait for it (asked once
  the lock is found taken; before, the name was read first and mostly said "draw").
  `PS4RL_GPU_PROFILE=1` adds the GPU time of draws and dispatches and the most
  expensive (vertex, pixel) program pairs and compute programs to the stats, named by the
  programs' hashes as in `PS4RL_DUMP_SHADERS`, and, where the driver has
  VK_KHR_pipeline_executable_properties, each compute pipeline's statistics (registers, binary
  size) once. `PS4RL_DUMP_SPIRV=<dir>` names each translation `<stage>_<program hash>_<n>.spv`.
- **Guest memory in place**: with VK_EXT_external_memory_host the renderer imports each
  host allocation holding a buffer (VirtualQuery finds it; whole allocations, cached) and binds
  buffers, index buffers, indirect arguments and the GDS straight from guest memory, so the GPU
  reads and writes the PS4's unified memory like the real one. Descriptor offsets are aligned
  down and the shader adds the rest (one constants-block word per buffer). V# sizes running past
  the allocation are cut there; a buffer with nothing mapped binds zeros. Memory that cannot be
  imported is copied into the upload ring as before. The command processor's own memory writes
  (end-of-pipe labels, EOS stores, WRITE_DATA, DMA_DATA copies and fills) are recorded as GPU
  transfers after the work before them (`Renderer::write_after`, `fill_after`, `copy_after`), so
  nothing waits for that work; the title sees a label once the GPU reaches it, and compute-queue
  doorbells submit what they recorded. Occlusion dumps (counts made up here) are written the
  same way. End-of-pipe interrupts are raised from the renderer's completion thread once the GPU
  finished the work before them (`Renderer::after_gpu`: a fence-only submission per interrupt).
  A WAIT_REG_MEM goes on when memory already holds the value or when a label recorded on the
  GPU before it will (`Renderer::pending_write`: work recorded later runs after it); otherwise
  it waits for the recorded work (`Renderer::sync`), as does memory that is not imported.
  Flips do not wait either: the display buffer is copied to a host buffer on the GPU, and the
  completion thread hands the pixels to a flip thread, which completes the flip (vertical blank
  included) while the command processor records the next frame (`read_target_async`). The
  read-back turns 8-bit buffers into display pixels by the VideoOut pixel format (RGBA or BGRA)
  and 2_10_10_10 targets by the swap the title drew them with (red in the high bits with
  SWAP_ALT, `gnm::display_pixel_10`), keeping each channel's top 8 bits.
  PS4RL_DUMP_TARGETS makes the flip it dumps at synchronous. 64 submissions may be in flight,
  since every interrupt and doorbell submits (about 30 a frame in the test title's open areas,
  mostly compute doorbells): with 8, recording waited for the GPU at almost every doorbell -
  holding the renderer's lock, so the graphics queue waited too - and recording and GPU work
  ran one after the other (8 frames a second in the fish cannery, about 21 with 64). The
  submissions share one upload ring (512 MiB), each taking the next part of up to 64 MiB;
  recording waits for an old submission when the part it needs is still in use or its slot
  comes round again.
- **Video-memory copies of read-only buffers** (on; `PS4RL_RESIDENT_BUFFERS=0` binds everything
  in place): imported guest memory is host memory the GPU reads over the bus. A buffer binding
  any stage only reads (`ShaderBinding::written` false) of up to 4 MiB, and a direct draw's
  index buffer, is copied into video memory once and bound from there while nothing has
  written the range since. CPU writes are caught by libkernel's guest watch
  (`ps4/guest_watch.h`): the range's 64 KiB units are made read-only, the first write to a unit
  faults, is recorded and goes through; file reads into guest memory are noted before the OS
  writes; unmapping or re-protecting forgets units; units written again and again ("hot", per
  frame constants) and aliased direct memory are not watched and stay in place. A file read
  holds its buffer's units unwatchable until it returns (`begin_write` / `end_write`): the
  renderer, on another thread, could otherwise protect them again mid-read. GPU writes
  (written bindings, the command processor's GPU-side writes) drop the copies of the pages
  they touch, and a range with GPU writes in unfinished work is bound in place. Copies are made
  by the GPU in a prologue command buffer ahead of the submission that first binds them, into
  64 MiB device-local chunks (power-of-two blocks; up to 1.5 GiB or a quarter of the largest
  device-local heap, `PS4RL_RESIDENT_MB`; the copies bound longest ago are dropped when full).
  Test title's docks: 13 -> 20 fps, GPU time per frame 61 -> 41 ms, about 200 MiB held and
  nothing copied again once warm. (The earlier per-submission copies, without write tracking,
  re-copied about 1 GB/s and cost the CPU as much as they saved the GPU.)
  Upload rings (constants) are in host-writable video memory when the device has at least
  1 GiB of it (resizable BAR; `PS4RL_RING_IN_HOST=1` keeps them in host memory).
- **GPU-written shadows** (on; `PS4RL_GPU_SHADOWS=0` writes guest memory in place): shaders'
  writes to imported guest memory go to a video-memory shadow of the 1 GiB window around them
  (host-visible device memory, resizable BAR; up to 40% of that heap, `PS4RL_SHADOW_MB`). Each
  64 KiB page is Host (guest memory current), Both (the shadow holds a copy) or Gpu (only the
  shadow is current). A written binding hands its pages to the GPU: libkernel's guest watch
  owns them (`guest_watch::own`: no access for the CPU), Host pages are copied into the shadow
  first (the shader may write only part), and reads bind the shadow while any page of the range
  is Gpu. The first CPU access to an owned page faults; the watch asks the renderer
  (`Renderer::fetch_owned`), which waits for the GPU work that wrote it and copies the page back
  from the mapped shadow (a fetch in the middle of recording a draw takes a snapshot and copies
  the page back on the GPU before the next command-processor write). Command-processor writes
  reach the shadow too. Pages the watch will not own (hot units: the CPU writes them every
  frame, or took them back 8 times) keep the write in guest memory as before, Gpu pages of the
  range copied back first; ownability is settled before anything is copied in (small ranges
  and a range's ends on such pages are written in the shadow anyway and copied back: records
  and edges, see Where the time goes). Test title's
  docks: about 30 such pages (48-byte counters); about 0.5 GB/s copied into shadows for the
  first 90 s of a run (loading, the intro), about 20 MB/s after; no visible difference in frames over 110 s
  and a camera turn.
  Two rules keep pages from going back and forth (the test title after the crash on the road:
  4.4 GiB uploaded in five seconds, 20 fps; with them 20 MiB and 27.6; the docks 40.3 -> 42.6):
  - A read through a shadow uploads every Host page of its range that cannot be watched, for
    every submission. Where that is at least `kWideRead` (8) times the pages the shadow is
    newer on, those go back to guest memory instead (`pages_to_guest`) and the range is read
    in place: the title binds its whole per-frame heap (512 MiB) as one buffer, with one page
    in it a job had written and 254 the CPU writes every frame.
  - A page brought back `kBounces` (32) times within `kBounceEpochs` submissions stays in
    guest memory, hot as one the guest watch gave up on: the title's 12 MiB skinning pools
    hold a page the CPU writes too, so a job binding a pool whole writes in place and brings
    back every page narrower accesses had taken into video memory.
  A page on its way back is not guest memory's yet: a CPU access to it waits for that
  submission (`fetch_owned`; before, it was handed over at once and the copy landed on top
  of whatever the CPU did next). A page the renderer itself reads in the middle of recording
  a draw gets the bytes so far; if the current submission writes it, it goes back to the CPU at
  once and only the ranges that submission's bindings write are copied back after (a few per
  page, else the whole page); if its whole-page copy is already recorded, it stays owned but
  readable (`guest_watch::Fetched::BytesSoFar`) and a CPU write waits for the copy (making
  every such page wait cost Bloodborne's character screen 30 -> 0.8 fps). And a watched page is checked for CPU writes again once it is owned: a
  write between the first check and `own()` was missing from the shadow. Both let Bloodborne's
  command buffers, sharing 64 KiB pages with GPU-written data, lose dwords around its opening
  movie (`PS4RL_CHECK_SUBMIT=1` walks each submitted buffer's packets as it is submitted and,
  for a malformed one, names the submitting thread and the dwords that still change after).
  Tried and dropped: units fetched back for reads going hot only in a storm (the docks fell
  to 27 fps: each such read waits for the GPU); showing such a unit the GPU's bytes on a read
  without taking it from the GPU (guest watch `allow_reads`: worked, but the pages that
  poison the pools are written by the CPU too, and the docks fell to 35 fps).
- **Compute**: dispatches (direct and indirect, every queue) run as Vulkan compute pipelines.
  The translator maps COMPUTE_PGM_RSRC2's group ids, TG_SIZE and thread ids to WorkgroupId /
  LocalInvocationId, LDS to Workgroup memory (LDS_SIZE x 128 dwords), S_BARRIER to a workgroup
  control barrier, buffer stores and atomics to storage-buffer writes (active lanes only), and
  DS_APPEND / DS_CONSUME on the GDS to one atomic per subgroup. Vertex and pixel shaders use
  LDS too, for registers a large shader has to spill (each lane at its number times four
  plus a slot's offset: the test title's skin shader, which left faces black while it was
  refused): there every invocation has an array of its own (Private; 64 lanes' dwords past
  the farthest offset in the program), so what one lane stores another cannot load, and LDS
  counters are refused. GCN waves are 64 lanes; this
  GPU's subgroups may be 32, so a wave's lane masks cover half of it (correct for the
  per-subgroup patterns seen so far). IMAGE_STORE writes a GPU-resident image kept with the
  render targets (keyed by the T# base), so later draws sample what compute wrote; 1D, 3D and
  2D-array images a shader writes are kept the same way (`images_1d`, `volumes`: new ones start
  as zeros, and an array's T# sees its BASE_ARRAY..LAST_ARRAY slices), cube images not yet.
  Image atomics (IMAGE_ATOMIC_*) need the image to be one 32-bit integer channel and bind an
  R32 view. Only what shaders write is in such an image: one the CPU or a DMA fills is not seen yet.
  Render targets are storage images too where the format allows. A store follows the T#'s
  channel select like a read does: each component goes to the memory channel it would be read
  from (a B G R A target's X is channel 2). Not yet: table loads through
  pointers the shader computes, 64-bit floats.
- **Depth fast clears through HTILE**: a depth buffer with DB_Z_INFO.TILE_SURFACE_ENABLE has a
  hierarchical-Z buffer (HTILE, one dword per 8x8 tile, at DB_HTILE_DATA_BASE). Titles clear such
  a depth buffer by writing its HTILE buffer, not by drawing: Bloodborne clears the 0x30000 bytes
  at its scene depth's HTILE base with a compute shader and never draws a clear, so the depth
  image here, which has no HTILE, kept old depth and its G-buffer draws (LEQUAL) failed. The
  renderer learns each depth target's HTILE base from the draws using it; any GPU write
  (command-processor fill or a shader's buffer stores) that covers at least three quarters of
  that buffer, and is not more than twice its size (shaders bind gigabyte-wide buffers they
  barely store to), marks the target cleared, and the next draw on it first clears the image to
  DB_DEPTH_CLEAR (and DB_STENCIL_CLEAR). Partial (per-tile) HTILE writes are not modelled.
  Stats: "depth fast clears through HTILE"; `PS4RL_TRACE_HTILE=<n>` names the first n clears.
- **Constant engine**: a submission's constant command buffer runs alongside its draw command
  buffer (`CommandProcessor::execute_pair`): WRITE_CONST_RAM / LOAD_CONST_RAM fill a 48 KiB CE
  RAM, DUMP_CONST_RAM writes it to guest memory at once, in command order (it holds the
  descriptor tables and constants of the draws that follow, read when they are recorded; on the
  GPU timeline the draws read stale tables),
  and the counters keep the two in step - the draw engine's WAIT_ON_CE_COUNTER runs the CE
  until it blocks on WAIT_ON_DE_COUNTER_DIFF (it may run that many dumps ahead of the draws
  reading them) or ends; INCREMENT_CE_COUNTER / INCREMENT_DE_COUNTER count. Bloodborne uses
  it once a game is loaded.
- **Occlusion queries**: EVENT_WRITE ZPASS_DONE / PIXEL_PIPE_STAT_DUMP write 8 depth blocks'
  counts (bit 63 set), each larger than the last: pixels are not counted, so queried objects
  count as visible and are drawn.
- **Presenting**: a flip reads back the render target at the display buffer's address and hands
  the RGBA pixels to the VideoOut presenter (black when nothing was drawn there).
  `PS4RL_DUMP_FRAMES=<dir>` writes one presented frame per 60 (`PS4RL_DUMP_FRAMES_EVERY=<n>`: per n) as PNG,
  none before `PS4RL_DUMP_FRAMES_FROM=<n>` (with EVERY=1: consecutive frames, to study flicker).
  F9 in the title's window writes the next 60 frames to `captures/<date>_<time>/` under the
  working directory (what a flicker looks like, from where it is seen).
- **Diagnostics**: `PS4RL_TRACE_DRAWS=<n>` prints the first n distinct render states,
  `PS4RL_TRACE_TEXTURES=<n>` the first n image bindings and render targets.

Test title: the intro movie (H.264 decoded by Media Foundation, converted from NV12 by the
title's own pixel shader, translated here) and then the title screen ("Continue", with the
title's own BC textures, 1D-untiled) render and are presented at 1920×1080 with no
validation-layer errors.

**Performance.** Three submissions are in flight: each frame slot has its own command buffer,
fence, upload ring (128 MiB) and descriptor pool, and is waited for only when it comes round
again. The displayed target is read back into host-cached memory (reading the write-combined
upload ring was ~66 ms a frame). Title screen, Release build (`tools/run_title.ps1 -Release`,
built in build-release/): 26–27 frames a second, was 10 (synchronous) and 3.8 (debug build). The
`PS4RL_STATS` line now also reports the renderer's recording, GPU-wait and read-back times.
Next: present from the renderer's own device instead of reading frames back, import guest memory
(VK_EXT_external_memory_host) instead of copying buffers, and cache descriptor sets.

## Frame capture and replay

A graphics question asked of a running title costs a run: boot, menus, loading, minutes each
time. A capture takes one frame's GPU work off the title; `ps4rl_replay` runs it again through
the same command processor and renderer, with no game process, in seconds.

**Capturing.** `PS4RL_CAPTURE_FRAME=<n>` with `PS4RL_CAPTURE_DIR=<dir>` (a folder outside the
repository: a capture holds the title's assets and never leaves the machine) records frame n,
numbered as `PS4RL_DUMP_FRAMES` numbers frames (flips with nothing drawn do not count);
`PS4RL_CAPTURE_FRAMES=<k>` records frames n-k+1 to n. `PS4RL_CAPTURE_EXIT=1` ends the
process 3 s after the capture is complete (the frame dumps of the same frames are written
meanwhile). What is recorded (`src/capture.cpp`, format in `include/ps4/gnm_capture.h`):

- every submission made for those frames, graphics and compute (`sceGnmSubmit*`,
  `sceGnmDingDong`), with its command words as submitted and their guest addresses, and every
  indirect buffer its processor ran, as it read it then (titles rebuild command memory each
  frame: a compute doorbell is one INDIRECT_BUFFER packet, and the buffer it names holds the
  frame's dispatches);
- each queue's command-processor state when its first recorded submission starts (registers,
  CE RAM, index and indirect-argument bases, counters);
- the order the queues took turns in: a position in one sequence for each submission's start on
  its queue and for each WAIT_REG_MEM, when the queue went on past it, and whether it held the
  queue (its value was not there yet) or was met at once. A met wait is a turn too: the other
  queue's work it waited for ran before it;
- when the title submits frame n's flip (on its own thread, before the flip goes to the queue):
  every committed guest mapping libkernel knows and the executable's sections
  (`sceKernelVirtualQuery`), pages of zeros left out, and the GDS. Pages the renderer's
  GPU-written shadows own are read through the guest watch, which fetches them.
  `memory.bin` is written then; `commands.bin` (and a readable `capture.txt`) once the queues
  have run every recorded submission.

**Replaying.** `ps4rl_replay <capture dir> [<output dir>]` (built next to the libraries; the
MinGW runtime first on `PATH`). The launcher maps each memory region at its own address before
it loads any library of ours, so no allocation of theirs can be there first (a region it cannot
map is named; address-space layout is random, so running again helps), then loads
libSceGnmDriver and calls its `ps4_gnm_replay`. Every queue gets a command processor with its
saved state and a thread of its own, and the threads run one at a time, in the live run's
order: a submission starts when the live run started it (its indirect buffers written back to
guest memory first), and at each WAIT_REG_MEM its queue hands the turn on until the live run's
queue went on past it (a wait that held the queue there syncs the renderer first, as there).
No wait looks at memory, which holds the frame's end. Draws are
recorded on the queue's own thread (`PS4RL_DRAW_THREAD=0` is the default here), so the renderer
records the same work in the same order every time. Each flip's display buffer is written as
`<output dir>/frame_<n>.png` (the live run's frame numbers); the output directory defaults to
`replay_<date>_<time>_<pid>` in the working directory, so several replays of one capture can
run at once - the capture itself is only read.

The `PS4RL_*` diagnostics work as in a live run and count frames as the live run did
(`Renderer::set_frame_number`): `PS4RL_TRACE_FRAME=<n>`, `PS4RL_DUMP_TARGETS_BEFORE`,
`PS4RL_DUMP_TARGETS_FRAMES`, `PS4RL_TRACE_PROGRAM`, `PS4RL_DUMP_SHADERS`, `PS4RL_SKIP_PROGRAMS`...
A capture run leaves GPU writes in guest memory (no shadows, unless `PS4RL_GPU_SHADOWS=1`): the
memory file is guest memory as it is, and bytes only a shadow held - what the GPU wrote in
earlier frames, such as Bloodborne's exposure and the constants built from it - were missing,
so a gameplay replay came out black.
`PS4RL_DUMP_TARGETS` without `_BEFORE` dumps at the last captured frame, or at
`PS4RL_DUMP_TARGETS_AT` when that names a captured frame. `PS4RL_REPLAY_REPEAT=<r>` replays the
frames r times in a row (memory as the passes before left it; later passes' PNGs are
`frame_<n>_r<k>.png`): `PS4RL_SHADER_EXPORT` keeps the frame after the one that arms it, so
with one captured frame use `PS4RL_SHADER_EXPORT_FRAME=1` and `PS4RL_REPLAY_REPEAT=2`.

**Limits** (said here rather than solved):

- Images the GPU keeps across frames start empty: render targets drawn in earlier frames
  (history buffers for temporal effects, shadow maps or atlases updated only some frames,
  exposure adapted over time) read as the renderer's stand-ins, or as whatever guest memory
  holds at their address. Capturing two or three frames (`PS4RL_CAPTURE_FRAMES`) lets the
  first ones draw what the last reads.
- Guest memory is as it was when frame n's flip was submitted, for all captured frames: data
  the CPU rewrote after submitting it (single-buffered constants of an earlier captured frame)
  and buffers the GPU carries from frame to frame (particle state, counters) are as the end of
  frame n left them - by then the GPU had run part of frame n already.
- The order the queues take turns in is the live run's at the granularity of submissions and
  of waits: a compute batch the live run recorded between two draws of a
  graphics submission it did not wait for is recorded after that submission here. Work that
  depends on such an order was a race in the live run too.
- Thread stacks are not captured (libkernel does not report them); nothing the GPU reads is
  expected there.

## Stages

| Stage | Goal | State |
|---|---|---|
| G0 | Name every GNM import of the test title (`docs/nids_extra.csv`) | done |
| G1 | Driver without drawing: queues, submissions, sync packets (memory writes, waits, end-of-pipe events), flips of black frames; draws/dispatches counted, not rendered | done: the test title's main loop runs at 60 flips/s (`PS4RL_STATS=1` prints the rates) |
| G2 | First pixels: render and present the displayed buffer | done: the test title's intro movie renders and is presented (Vulkan) |
| G3 | Rendering: GCN → SPIR-V, pipeline state from registers, draws, textures | in progress: draw-time translation (descriptor tables, fetch shaders, lane masks, branches), shaders ready for 92.7 % of the test title's draws; next: untiled textures, depth, more formats and performance |
