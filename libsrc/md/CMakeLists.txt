add_library(dark_md STATIC
  debug.c
  fancy.c
  hitdet.c
  light.c
  md.c
  mipmap.c
  render.c
  scale.c
  shear.c
  utils.c
)
dark_configure_library(dark_md)

if(DARK_PLATFORM_PS2)
  # The EE has no double-precision FPU: unsuffixed constants (1.0) made the
  # render path call soft-float routines per vertex and polygon.
  target_compile_options(dark_md PRIVATE -fsingle-precision-constant)
  # Model transform, lighting and polygon loop run per vertex/polygon.
  set_source_files_properties(render.c light.c md.c PROPERTIES COMPILE_OPTIONS -O2)
endif()
