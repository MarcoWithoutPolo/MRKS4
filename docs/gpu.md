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

## Stages

| Stage | Goal | State |
|---|---|---|
| G0 | Name every GNM import of the test title (`docs/nids_extra.csv`) | done |
| G1 | Driver without drawing: queues, submissions, sync packets (memory writes, waits, end-of-pipe events), flips of black frames; draws/dispatches counted, not rendered | done: the test title's main loop runs at 60 flips/s (`PS4RL_STATS=1` prints the rates) |
| G2 | First pixels: detile and present flipped buffers (applying the port gamma the title set with sceVideoOutAdjustColor_); clears and DMA packets | |
| G3 | Rendering: GCN → SPIR-V, pipeline state from registers, draws, textures | |
