add_library(dark_dispdev STATIC
  dispbase.cpp
  display.cpp
  $<IF:$<BOOL:${DARK_PLATFORM_PS2}>,ps2_window.cpp,sdl_window.cpp>
  $<$<NOT:$<BOOL:${DARK_PLATFORM_PS2}>>:sdl_vulkan.cpp>
)
dark_configure_library(dark_dispdev)

if(DARK_PLATFORM_PS2)
  return()
endif()
target_link_libraries(dark_dispdev PUBLIC Vulkan::Vulkan)
if(ANDROID)
  target_include_directories(dark_dispdev SYSTEM PRIVATE
    "${DARK_VULKAN_HEADERS_SOURCE}/include")
endif()
