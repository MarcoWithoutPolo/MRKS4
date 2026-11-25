ps4_add_library(libSceGnmDriver LINK Threads::Threads libSceVideoOut)
# include/ps4/spirv_module.h exposes the SPIR-V enums to its users (the translator's tests).
target_link_libraries(libSceGnmDriver PUBLIC SPIRV-Headers::SPIRV-Headers)
