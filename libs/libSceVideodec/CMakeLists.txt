ps4_add_library(libSceVideodec)
if(WIN32)
  # Media Foundation (an OS component) decodes H.264.
  target_link_libraries(libSceVideodec PRIVATE mfplat mfuuid wmcodecdspuuid ole32)
endif()
