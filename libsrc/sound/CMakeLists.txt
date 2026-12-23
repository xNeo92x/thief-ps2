add_library(dark_sound STATIC
  factory.cpp
  fade.cpp
  lgsndid.cpp
  mixer.cpp
  openal_loader.cpp
  openal.cpp
  platform.cpp
  sample.cpp
  sndfmt.cpp
  timelog.cpp
  volconv.cpp
)
dark_configure_library(dark_sound)

if(DARK_PLATFORM_PS2)
  get_target_property(dark_sound_sources dark_sound SOURCES)
  list(REMOVE_ITEM dark_sound_sources openal_loader.cpp openal.cpp platform.cpp)
  list(APPEND dark_sound_sources ps2_audsrv.cpp platform_ps2.cpp)
  set_target_properties(dark_sound PROPERTIES SOURCES "${dark_sound_sources}")
  target_link_libraries(dark_sound PUBLIC audsrv)
  # The mixing loops (ps2_mix.h) at -O2 over the size-optimized default.
  set_source_files_properties(ps2_audsrv.cpp PROPERTIES COMPILE_OPTIONS -O2)
endif()
