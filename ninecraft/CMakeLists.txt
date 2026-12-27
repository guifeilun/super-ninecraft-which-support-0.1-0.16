cmake_minimum_required (VERSION 3.1)

project(ninecraft-core)

file(GLOB_RECURSE SOURCE_FILES CONFIGURE_DEPENDS src/*.c)

add_executable(ninecraft ${SOURCE_FILES} ../stb/stb_vorbis.c)
target_include_directories(ninecraft PUBLIC include/)
target_link_libraries(ninecraft ${CMAKE_DL_LIBS} zlibstatic SDL2::SDL2 SDL2main glad ancmp)
if(MINGW)
  # The engine wants a deep stack; give the real thread stack room instead of
  # switching ESP onto a heap buffer each frame.
  target_link_options(ninecraft PRIVATE -Wl,--stack,33554432)
  # 32-bit build without LARGE_ADDRESS_AWARE only gets 2 GB of user address
  # space.  A 0.14 client texture-loading its way through a level walks into
  # that ceiling and malloc() starts failing, which is the silent exit (no
  # exception, no dump) seen after a while of play.  Opt in to the full 4 GB
  # the 64-bit host can give us.
  target_link_options(ninecraft PRIVATE -Wl,--large-address-aware)
  # ...but binutils still emits DllCharacteristics 0x140 for this target, so set
  # the bit on the produced image as well.
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_custom_command(TARGET ninecraft POST_BUILD
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../tools/set_laa.py
              $<TARGET_FILE:ninecraft>)
  endif()
endif()
if(WIN32)
  # timeBeginPeriod(1): without a 1 ms timer resolution SDL_Delay() rounds up to
  # the ~15.6 ms system tick, which makes 60 fps pacing impossible.
  target_link_libraries(ninecraft winmm imm32)
endif()
include_directories(ninecraft PUBLIC include/)
