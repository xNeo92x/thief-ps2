if(DARK_PLATFORM_PS2)
  # PlayStation 2: Graphics Synthesizer backend through gsKit (no Vulkan).
  add_library(dark_lgd3d STATIC
    legacy_driver.cpp
    legacy_textures.cpp
    legacy_primitives.c
    legacy_texture_manager.c
    ps2/gs_backend.c
    ps2/gs_runtime.cpp
  )
  dark_configure_library(dark_lgd3d)
  target_link_libraries(dark_lgd3d PRIVATE gskit dmakit)
  # Hot path (canvas conversion, GIF packets): -O2 over the size-optimized
  # Release default (menus ran at 35 fps with -Os, 58 with -O2/-O3).
  set_source_files_properties(ps2/gs_backend.c PROPERTIES COMPILE_OPTIONS -O2)
  return()
endif()

add_library(dark_lgd3d STATIC
  legacy_driver.cpp
  legacy_textures.cpp
  legacy_primitives.c
  legacy_texture_manager.c
  vulkan.cpp
  vulkan_context.cpp
  vulkan_render_backend.cpp
  vulkan_scene_renderer.cpp
)
dark_configure_library(dark_lgd3d)

target_link_libraries(dark_lgd3d PRIVATE Vulkan::Vulkan)
if(ANDROID)
  target_include_directories(dark_lgd3d SYSTEM PRIVATE
    "${DARK_VULKAN_HEADERS_SOURCE}/include")
endif()
if(DEFINED DARK_VULKAN_SHADER_DIR)
  target_compile_definitions(dark_lgd3d PRIVATE
    DARK_VULKAN_SHADER_DIR="${DARK_VULKAN_SHADER_DIR}")
endif()
if(TARGET dark_vulkan_shaders)
  add_dependencies(dark_lgd3d dark_vulkan_shaders)
endif()
