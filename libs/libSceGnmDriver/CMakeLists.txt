ps4_add_library(libSceGnmDriver LINK Threads::Threads libSceVideoOut libkernel)
# include/ps4/spirv_module.h exposes the SPIR-V enums to its users (the translator's tests).
target_link_libraries(libSceGnmDriver PUBLIC SPIRV-Headers::SPIRV-Headers)
# The renderer loads the Vulkan driver at run time (src/vk_device.cpp): headers only.
target_link_libraries(libSceGnmDriver PRIVATE Vulkan::Headers ${CMAKE_DL_LIBS})
