ps4_add_library(libSceImeDialog)
if(WIN32)
  target_link_libraries(libSceImeDialog PRIVATE user32)  # the keyboard window
endif()
