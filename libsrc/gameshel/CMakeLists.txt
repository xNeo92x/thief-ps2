add_library(dark_gameshel STATIC
  gameshell.cpp
  $<IF:$<BOOL:${DARK_PLATFORM_PS2}>,ps2_events.cpp,sdl_events.cpp>
)
dark_configure_library(dark_gameshel)
