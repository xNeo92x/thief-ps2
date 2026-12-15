add_library(dark_input STATIC
  gamepad.cpp
  guids.c
  input.cpp
  inpinit.c
  kbasctab.cpp
  kbcntry.c
)
dark_configure_library(dark_input)

if(DARK_PLATFORM_PS2)
  get_target_property(dark_input_sources dark_input SOURCES)
  list(REMOVE_ITEM dark_input_sources gamepad.cpp)
  list(APPEND dark_input_sources ps2_gamepad.cpp)
  set_target_properties(dark_input PROPERTIES SOURCES "${dark_input_sources}")
  target_link_libraries(dark_input PUBLIC pad)
endif()
