ps4_add_library(libSceAvPlayer LINK libkernel)
if(WIN32)
  # Media Foundation's source reader (an OS component) demuxes and decodes movies.
  target_link_libraries(libSceAvPlayer PRIVATE mfplat mfreadwrite mfuuid shlwapi ole32 propsys)
endif()
