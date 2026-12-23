// The IOP libraries fastfile.c calls. The tables are read by the IOP's
// loader, so this file is built with -fno-toplevel-reorder.
#include <bdm.h>
#include <iomanX.h>
#include <irx.h>
#include <loadcore.h>
#include <stdio.h>
#include <sysclib.h>
#include <sysmem.h>

bdm_IMPORTS_start
I_bdm_get_bd
bdm_IMPORTS_end

iomanX_IMPORTS_start
I_iomanX_open
I_iomanX_close
I_iomanX_read
I_iomanX_lseek
I_AddDrv
I_DelDrv
I_iomanX_ioctl2
iomanX_IMPORTS_end

stdio_IMPORTS_start
I_printf
stdio_IMPORTS_end

sysclib_IMPORTS_start
I_memcmp
I_memcpy
I_memset
I_strcmp
I_strcpy
I_strlen
sysclib_IMPORTS_end

sysmem_IMPORTS_start
I_AllocSysMemory
I_FreeSysMemory
sysmem_IMPORTS_end
