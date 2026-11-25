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
- **User data.** The 16 user-data SGPRs (SPI_SHADER_USER_DATA_*) are a uniform block at set 0,
  binding 0, copied into s0–s15 on entry.
- **Resources.** Each V# / T# / S# the program uses becomes a binding of set 0 (storage buffer,
  sampled image, sampler), recorded with the SGPR it came from; the draw binds what the
  descriptor names. Buffer addresses are computed in the shader relative to the bound V# base,
  with the stride read from the descriptor (V#: base [47:0], stride [61:48]; address = base +
  soffset + offset + voffset + stride × index, ISA §8.1).
- **Inputs / outputs.** Vertex shaders: v0 = vertex index, `exp pos0` = Position, `exp paramN` =
  location N. Pixel shaders: V_INTERP of attribute N reads location N (remapped through
  SPI_PS_INPUT_CNTL_N), `exp mrtN` = colour location N; compressed exports are unpacked halves.
- **EXEC.** Only "every lane" is modelled: EXEC may be copied, saved and restored (also through
  SGPR pairs) and put in whole-quad mode; anything that could clear lanes throws.

Everything else throws `... is not translated yet`, so a draw that needs it is skipped loudly.
`ps4rl_gcn_dis --translate --spv <dir>` translates dumped programs and reports why the rest do
not; every translated program passes `spirv-val`. Test title, 275 vertex and pixel programs:
34 translate. The remaining blockers, in order of how many programs they stop:

1. Descriptors read from tables in memory (`S_LOAD_DWORDX4/X8` through a pointer in user data):
   136 programs. Plan: the draw resolves each table load from guest memory and passes the
   resolved words to the shader.
2. Fetch shaders: vertex shaders begin with `S_SWAPPC_B64 s[0:1], s[0:1]`, calling a fetch
   subroutine (address in user data) that loads the vertex attributes and returns with
   S_SETPC_B64: 70 programs. Plan: inline the fetch program at translation; the cache key is
   the pair of programs.
3. Vector compares and branches (per-lane masks, control flow): about 25 programs.

## Stages

| Stage | Goal | State |
|---|---|---|
| G0 | Name every GNM import of the test title (`docs/nids_extra.csv`) | done |
| G1 | Driver without drawing: queues, submissions, sync packets (memory writes, waits, end-of-pipe events), flips of black frames; draws/dispatches counted, not rendered | done: the test title's main loop runs at 60 flips/s (`PS4RL_STATS=1` prints the rates) |
| G2 | First pixels: detile and present flipped buffers (applying the port gamma the title set with sceVideoOutAdjustColor_); clears and DMA packets | |
| G3 | Rendering: GCN → SPIR-V, pipeline state from registers, draws, textures | in progress: decoder and translator (34 of 275 programs, all valid SPIR-V); next: descriptor tables, fetch shaders, control flow |
