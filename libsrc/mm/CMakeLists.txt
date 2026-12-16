add_library(dark_mm STATIC
  debug.c
  render.c
  sortpoly.c
  xformseg.c
)
dark_configure_library(dark_mm)

if(DARK_PLATFORM_PS2)
  # The EE has no double-precision FPU: unsuffixed constants (1.0) made the
  # render path call soft-float routines per vertex and polygon.
  target_compile_options(dark_mm PRIVATE -fsingle-precision-constant)
endif()
