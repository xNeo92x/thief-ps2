# Storage benchmark ELF.  Requires ps2dev (PS2SDK set).
EE_BIN = io_bench.elf
EE_OBJS = io_bench.o ps2dev9_irx.o bdm_irx.o bdmfs_fatfs_irx.o ata_bd_irx.o
EE_LIBS = -lpatches -ldebug

all: $(EE_BIN)

%_irx.c: $(PS2SDK)/iop/irx/%.irx
	bin2c $< $@ $*_irx

clean:
	rm -f $(EE_BIN) $(EE_OBJS) *_irx.c

include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.eeglobal
