# ps4_add_library(<module> [LINK <libs...>])
#
# Builds libs/<module>/ as a shared library named exactly <module>
# (libkernel.dll / libkernel.so — no extra "lib" prefix), compiling every
# src/*.cpp, including tools/gen_stubs.py output (src/*.gen.cpp).
function(ps4_add_library module)
  cmake_parse_arguments(ARG "" "" "LINK" ${ARGN})

  file(GLOB _sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
  if(NOT _sources)
    message(FATAL_ERROR "ps4_add_library(${module}): no sources in src/")
  endif()

  add_library(${module} SHARED ${_sources})
  set_target_properties(${module} PROPERTIES
    PREFIX ""
    OUTPUT_NAME "${module}")
  target_include_directories(${module} PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
  # PS4_BUILDING_LIBRARY switches PS4_API from dllimport to dllexport.
  target_compile_definitions(${module} PRIVATE PS4_BUILDING_LIBRARY=1)
  target_link_libraries(${module}
    PUBLIC ps4_common
    PRIVATE ps4rl_build_flags ${ARG_LINK})
  # libkernel holds process-wide state the inline code in ps4/common.hpp calls (survey mode),
  # so every other library - and whatever links one - links it too.
  if(module STREQUAL "libkernel")
    target_compile_definitions(${module} PRIVATE PS4_BUILDING_LIBKERNEL=1)
  else()
    target_link_libraries(${module} PUBLIC libkernel)
  endif()
endfunction()
