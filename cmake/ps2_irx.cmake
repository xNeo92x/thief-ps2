# Embeds the IOP modules src/entry/ps2_main.cpp loads, using ps2sdk's bin2c.
# Produces DARK_PS2_IRX_SOURCES.  Order matters only at load time.
set(DARK_PS2_IRX_MODULES
  sio2man padman libsd audsrv
  iomanX fileXio
  ps2dev9 bdm bdmfs_fatfs ata_bd usbd usbmass_bd)

set(DARK_PS2_IRX_SOURCES)
foreach(module IN LISTS DARK_PS2_IRX_MODULES)
  set(irx "$ENV{PS2SDK}/iop/irx/${module}.irx")
  set(out "${CMAKE_CURRENT_BINARY_DIR}/irx/${module}_irx.c")
  add_custom_command(
    OUTPUT "${out}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/irx"
    COMMAND "$ENV{PS2SDK}/bin/bin2c" "${irx}" "${out}" "${module}_irx"
    DEPENDS "${irx}"
    VERBATIM)
  list(APPEND DARK_PS2_IRX_SOURCES "${out}")
endforeach()

# Our own modules (src/entry/iop/<module>.c and <module>_imports.c), built
# with the IOP compiler the way ps2sdk's samples/Makefile.iopglobal does it.
set(DARK_PS2_OWN_IRX_MODULES fastfile)
set(iop_prefix "$ENV{PS2DEV}/iop/bin/mipsel-none-elf-")
set(iop_cflags -D_IOP -fno-builtin -G0 -Os -Wall -Wextra -msoft-float -mno-explicit-relocs
  "-I$ENV{PS2SDK}/iop/include" "-I$ENV{PS2SDK}/common/include")
foreach(module IN LISTS DARK_PS2_OWN_IRX_MODULES)
  set(source "${PROJECT_SOURCE_DIR}/src/entry/iop/${module}.c")
  set(imports "${PROJECT_SOURCE_DIR}/src/entry/iop/${module}_imports.c")
  set(base "${CMAKE_CURRENT_BINARY_DIR}/irx/${module}")
  add_custom_command(
    OUTPUT "${base}_irx.c"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/irx"
    COMMAND "${iop_prefix}gcc" ${iop_cflags} -c "${source}" -o "${base}.o"
    COMMAND "${iop_prefix}gcc" ${iop_cflags} -fno-toplevel-reorder -c "${imports}" -o "${base}_imports.o"
    COMMAND "${iop_prefix}gcc" ${iop_cflags} "-T$ENV{PS2SDK}/iop/startup/linkfile"
      -o "${base}.elf" "${base}.o" "${base}_imports.o" -nostdlib -dc -r
    COMMAND "${iop_prefix}strip" --strip-unneeded --remove-section=.pdr --remove-section=.comment
      --remove-section=.mdebug.abi32 --remove-section=.gnu.attributes
      -o "${base}.stripped.elf" "${base}.elf"
    COMMAND "$ENV{PS2SDK}/bin/iopfixup" --rb --irx1 --allow-zero-text
      -o "${base}.irx" "${base}.stripped.elf"
    COMMAND "$ENV{PS2SDK}/bin/bin2c" "${base}.irx" "${base}_irx.c" "${module}_irx"
    DEPENDS "${source}" "${imports}"
    VERBATIM)
  list(APPEND DARK_PS2_IRX_SOURCES "${base}_irx.c")
endforeach()
