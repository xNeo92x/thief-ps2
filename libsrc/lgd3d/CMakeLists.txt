if(DARK_PLATFORM_PS2)
  # VU1 microprogram for the GS backend, assembled with the ps2dev dvp-as.
  set(_vu1_src ${CMAKE_CURRENT_SOURCE_DIR}/ps2/vu1_lgd3d.vsm)
  set(_vu1_obj ${CMAKE_CURRENT_BINARY_DIR}/vu1_lgd3d.o)
  add_custom_command(
    OUTPUT ${_vu1_obj}
    COMMAND ${PS2DEV}/dvp/bin/dvp-as${_ps2_exe} ${_vu1_src} -o ${_vu1_obj}
    DEPENDS ${_vu1_src}
    COMMENT "Assembling VU1 microprogram vu1_lgd3d.vsm"
    VERBATIM)
  set_source_files_properties(${_vu1_obj} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

  # PlayStation 2: Graphics Synthesizer backend through gsKit (no Vulkan).
  add_library(dark_lgd3d STATIC
    legacy_driver.cpp
    legacy_textures.cpp
    legacy_primitives.c
    legacy_texture_manager.c
    ps2/gs_backend.c
    ps2/gs_runtime.cpp
    ${_vu1_obj}
  )
  dark_configure_library(dark_lgd3d)
  target_link_libraries(dark_lgd3d PRIVATE gskit dmakit)
  # Hot path (canvas conversion, GIF packets): -O2 over the size-optimized
  # Release default (menus ran at 35 fps with -Os, 58 with -O2/-O3).
  set_source_files_properties(ps2/gs_backend.c PROPERTIES COMPILE_OPTIONS -O2)
  # Per-vertex polygon conversion: at -Os PackColor/get_vertex_alpha stay
  # calls (~290 cycles per model vertex measured).
  set_source_files_properties(legacy_primitives.c PROPERTIES COMPILE_OPTIONS -O2)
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

if(DARK_PLATFORM_PS2)
  # The EE has no double-precision FPU: unsuffixed constants (1.0) made the
  # render path call soft-float routines per vertex and polygon.
  target_compile_options(dark_lgd3d PRIVATE -fsingle-precision-constant)
endif()
