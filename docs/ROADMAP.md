# Roadmap — where help is needed

Bigger areas, roughly in order of impact. Each has issues labelled with its area; pick one,
say in the issue that you are on it, and ask questions in Discussions.

## Graphics (`libs/libSceGnmDriver`)
- **Shadows:** one of inFAMOUS's shadow cascades comes out too dark; a CPU reference of the
  shader disagrees with the GPU result (`area:gpu`).
- **Rendering gaps:** rectangle-list draws, stores to 3D and cube-array images, more tiled
  texture layouts, mip levels of arrays and cubes.
- **Performance:** hundreds of small compute dispatches per frame; shader compile stalls;
  smarter barriers and memory residency.
- **Tools:** a way to export intermediate shader values for debugging.

## Command buffers and queues
- Bloodborne's submit-and-flip command-buffer size convention (it submits fewer dwords than it
  wrote).
- Compute queue registers (`SET_QUEUE_REG`) God of War writes.

## System libraries (`libs/`)
- Every line still open in [`docs/debt/`](debt/) — often small, self-contained, well suited to a
  first contribution. Pick the ones games stop at first (see compatibility reports).

## Audio
- ATRAC9 edge cases, the audio engine batch interface (`libSceAjm`), 3D audio.

## Platforms
- Linux output (`--target linux`): the relinker can parse and patch; emitting an ELF and the
  runtime pieces are still to do.

## Project
- More automated tests, a compatibility database, documentation for newcomers.
