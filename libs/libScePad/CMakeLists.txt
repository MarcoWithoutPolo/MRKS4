ps4_add_library(libScePad LINK libSceUserService)
if(WIN32)
  target_link_libraries(libScePad PRIVATE user32 setupapi hid)
endif()
