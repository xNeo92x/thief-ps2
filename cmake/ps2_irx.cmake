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
