add_library(dark_matrix STATIC
  dmat.c
  matang.c
  matangd.c
  matmat.c
  matmatd.c
  matrix.cpp
  matvec.c
  matvecd.c
  trans.c
  transd.c
  vec2.c
  vec2d.c
  vecang.c
  vecangd.c
  vecvec.c
  vecvecd.c
)
dark_configure_library(dark_matrix)

if(DARK_PLATFORM_PS2)
  # Unaligned-safe single-precision functions, see matrixs.h.
  set_source_files_properties(matang.c matmat.c matvec.c trans.c vec2.c vecang.c vecvec.c
    PROPERTIES COMPILE_DEFINITIONS MX_PS2_UNALIGNED)
endif()
