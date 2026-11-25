ps4_add_library(libSceAudioOut LINK libSceUserService Threads::Threads)
if(WIN32)
  target_link_libraries(libSceAudioOut PRIVATE ole32)
endif()
