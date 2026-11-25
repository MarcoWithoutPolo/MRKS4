# Header-only infrastructure shared by every replacement library.
add_library(ps4_common INTERFACE)
target_include_directories(ps4_common INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/common/include)

# One shared library per PS4 system module.
add_subdirectory(libkernel)
add_subdirectory(libSceVideoOut)
add_subdirectory(libSceGnmDriver)
add_subdirectory(libSceAudioOut)
add_subdirectory(libScePad)
add_subdirectory(libc)
add_subdirectory(libSceSysmodule)
add_subdirectory(libSceAppContentUtil)
add_subdirectory(libSceLibcInternal)
add_subdirectory(libScePlayGo)
add_subdirectory(libSceSystemService)
add_subdirectory(libSceNpManager)
add_subdirectory(libSceUserService)
add_subdirectory(libSceCommonDialog)
