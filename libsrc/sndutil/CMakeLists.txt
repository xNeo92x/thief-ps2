add_library(dark_sndutil STATIC
  foneshot.c
  fsplicer.c
  fstremer.c
  imaadpcm.cpp
  mstremer.c
  oneshot.c
  sndrezst.c
  splicer.c
  streamer.c
)
dark_configure_library(dark_sndutil)

if(DARK_PLATFORM_PS2)
  # The ADPCM decoder runs for every voice (-Os is the default there).
  set_source_files_properties(imaadpcm.cpp PROPERTIES COMPILE_OPTIONS -O2)
endif()
