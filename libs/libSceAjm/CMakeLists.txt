ps4_add_library(libSceAjm)
# The ATRAC9 decoder follows docs/audio/atrac9.md: double arithmetic without fused multiply-add.
target_compile_options(libSceAjm PRIVATE -ffp-contract=off)
