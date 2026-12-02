cmake_minimum_required(VERSION 3.21)

project(ps4-relinker
  VERSION 0.1.0
  DESCRIPTION "Clean-room AOT PS4 static relinker and binary translator"
  LANGUAGES C CXX)  # C: Zydis

# ---------------------------------------------------------------------------
# Global settings
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Only symbols marked PS4_API leave a shared library.
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

# Put every .exe/.dll/.so in one folder so tests find the libraries on Windows.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(PS4RL_BUILD_TESTS "Build unit tests" ON)
option(PS4RL_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "ps4-relinker requires a 64-bit (x86-64) toolchain.")
endif()

# PS4 guest code calls our libraries with the System V x86-64 ABI. MSVC's cl.exe
# cannot declare sysv_abi functions; clang-cl and MinGW-w64 GCC can.
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  message(WARNING
    "MSVC cl.exe cannot emit System V ABI exports. The libraries will build, "
    "but translated binaries cannot call them. Use clang-cl or MinGW-w64.")
endif()

# ---------------------------------------------------------------------------
# Shared warning / exception settings
# ---------------------------------------------------------------------------
add_library(ps4rl_build_flags INTERFACE)
if(MSVC)
  # /EHs (not /EHsc): extern "C" stubs are allowed to throw UNIMPLEMENTED errors.
  string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
  target_compile_options(ps4rl_build_flags INTERFACE /EHs /W4 /permissive- /utf-8)
  if(PS4RL_WARNINGS_AS_ERRORS)
    target_compile_options(ps4rl_build_flags INTERFACE /WX)
  endif()
else()
  target_compile_options(ps4rl_build_flags INTERFACE -Wall -Wextra -Wpedantic)
  if(PS4RL_WARNINGS_AS_ERRORS)
    target_compile_options(ps4rl_build_flags INTERFACE -Werror)
  endif()
endif()
target_compile_definitions(ps4rl_build_flags INTERFACE
  PS4RL_VERSION="${PROJECT_VERSION}")

find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# Native replacement libraries (libs/)
# ---------------------------------------------------------------------------
include(cmake/Ps4Library.cmake)
# ---------------------------------------------------------------------------
# Khronos Vulkan-Headers (Apache-2.0): API headers only. libSceVideoOut loads the Vulkan
# driver (vulkan-1.dll / libvulkan.so.1) at run time, so no SDK or loader is needed to build.
# Offline builds: -DFETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS=<path to a Vulkan-Headers checkout>
# ---------------------------------------------------------------------------
include(FetchContent)
FetchContent_Declare(vulkan_headers
  GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
  GIT_TAG        v1.4.328
  GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(vulkan_headers)

# Khronos SPIRV-Headers (MIT-style Khronos licence): spirv.h enums for the shader translator
# (libs/libSceGnmDriver). Headers only; the tag matches the Vulkan-Headers release above.
# Offline builds: -DFETCHCONTENT_SOURCE_DIR_SPIRV_HEADERS=<path to a SPIRV-Headers checkout>
FetchContent_Declare(spirv_headers
  GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Headers.git
  GIT_TAG        vulkan-sdk-1.4.328.0
  GIT_SHALLOW    TRUE)
set(SPIRV_HEADERS_SKIP_EXAMPLES ON CACHE BOOL "" FORCE)
set(SPIRV_HEADERS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(spirv_headers)

add_subdirectory(libs)

# Local check: decode a title's ATRAC9 streams to .wav (tools/at9_wav.cpp).
add_executable(ps4rl_at9_wav tools/at9_wav.cpp)
target_link_libraries(ps4rl_at9_wav PRIVATE ps4rl_build_flags libSceAjm)

# Local check: disassemble GCN shaders dumped with PS4RL_DUMP_SHADERS (tools/gcn_dis.cpp).
add_executable(ps4rl_gcn_dis tools/gcn_dis.cpp)
target_link_libraries(ps4rl_gcn_dis PRIVATE ps4rl_build_flags libSceGnmDriver)

# Replay a frame capture (PS4RL_CAPTURE_FRAME) offline (tools/replay.cpp). It maps the capture's
# guest memory before loading libSceGnmDriver, so it does not link it: only its header-only
# capture format.
add_executable(ps4rl_replay tools/replay.cpp)
target_include_directories(ps4rl_replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/libs/libSceGnmDriver/include)
target_link_libraries(ps4rl_replay PRIVATE ps4rl_build_flags ${CMAKE_DL_LIBS})
add_dependencies(ps4rl_replay libSceGnmDriver)

# Local check: rank what the shader translator cannot do yet over folders of dumped shaders
# (tools/gcn_corpus.cpp; the survey itself is tools/gcn_corpus.hpp, tested by test_gcn_corpus).
add_executable(ps4rl_gcn_corpus tools/gcn_corpus.cpp)
target_link_libraries(ps4rl_gcn_corpus PRIVATE ps4rl_build_flags libSceGnmDriver Threads::Threads)

# ---------------------------------------------------------------------------
# Zydis x86-64 disassembler (MIT) - confirms patch sites before rewriting.
# Offline builds: -DFETCHCONTENT_SOURCE_DIR_ZYDIS=<path to a zydis checkout with submodules>
# ---------------------------------------------------------------------------
include(FetchContent)
set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_MAN OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(ZYDIS_FEATURE_ENCODER ON CACHE BOOL "" FORCE)  # re-encodes rewritten fs: instructions
set(ZYCORE_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zydis
  GIT_REPOSITORY https://github.com/zyantific/zydis.git
  GIT_TAG        v4.1.1
  GIT_SHALLOW    TRUE
  GIT_SUBMODULES_RECURSE TRUE)
# Zydis' own cmake_minimum_required(VERSION 3.9) triggers a deprecation notice in CMake 4;
# raise its policy floor for that subproject only (ignored by CMake < 4.0).
set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
FetchContent_MakeAvailable(zydis)
unset(CMAKE_POLICY_VERSION_MINIMUM)

# ---------------------------------------------------------------------------
# Relinker core + CLI (relinker/)
# ---------------------------------------------------------------------------
add_library(relinker_core STATIC
  relinker/code_extent.cpp
  relinker/elf_parser.cpp
  relinker/patcher.cpp
  relinker/pe_emitter.cpp
  relinker/nid_resolver.cpp)
target_include_directories(relinker_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/relinker)
# ps4_common: shared runtime ABI (ps4/runtime_abi.hpp) and the NidEntry layout.
target_link_libraries(relinker_core PUBLIC ps4rl_build_flags ps4_common PRIVATE Zydis)
if(NOT WIN32)
  target_link_libraries(relinker_core PRIVATE ${CMAKE_DL_LIBS})
endif()

add_executable(ps4-relinker relinker/main.cpp)
target_link_libraries(ps4-relinker PRIVATE relinker_core)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(PS4RL_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
