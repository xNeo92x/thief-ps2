if(DARK_PLATFORM_PS2)
  add_library(dark_actmovie STATIC ps2_movie.cpp)
  dark_configure_library(dark_actmovie)
  return()
endif()

add_library(dark_actmovie STATIC
  movie.cpp
  movie_audio_output.cpp
)
dark_configure_library(dark_actmovie)

target_link_libraries(dark_actmovie PUBLIC dark_ffmpeg)
