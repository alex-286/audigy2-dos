# Makefile for Open Watcom (wmake), builds the DOS programs in ../build/midi.
#
# Set up the compiler first, for example with C:\WATCOM\owsetenv.bat, then
# in this folder:
#   wmake          build the programs
#   wmake test     run them against a simulated card (needs Python and unicorn)

!ifndef %WATCOM
!error WATCOM is not set. Run owsetenv.bat from your Open Watcom folder first.
!endif

CFLAGS = -q -bt=dos -ms -3 -ox -w4 -we

BUILD = ../build/midi

PROBE      = $(BUILD)/midprobe.exe
PROBE_OBJS = $(BUILD)/midprobe.obj $(BUILD)/physmem.obj $(BUILD)/card.obj
CATCH      = $(BUILD)/midcatch.exe
CATCH_OBJS = $(BUILD)/midcatch.obj $(BUILD)/catch.obj $(BUILD)/catchres.obj &
             $(BUILD)/pmscan.obj $(BUILD)/physmem.obj $(BUILD)/card.obj
VOICE      = $(BUILD)/midvoice.exe
VOICE_OBJS = $(BUILD)/midvoice.obj $(BUILD)/voice.obj $(BUILD)/convert.obj &
             $(BUILD)/sf2.obj $(BUILD)/xms.obj $(BUILD)/pages.obj $(BUILD)/physmem.obj &
             $(BUILD)/card.obj

# The driver has three parts: what stays resident, the main program, and the engine, which
# is a 32 bit program behind the end of the EXE file.
DRIVER      = $(BUILD)/a2midi.exe
RES_OBJS    = $(BUILD)/drvres.obj $(BUILD)/drvscan.obj $(BUILD)/drvphys.obj
DRIVER_OBJS = $(RES_OBJS) $(BUILD)/a2midi.obj $(BUILD)/catch.obj $(BUILD)/pages.obj &
              $(BUILD)/voice.obj $(BUILD)/convert.obj $(BUILD)/sf2.obj $(BUILD)/xms.obj &
              $(BUILD)/physmem.obj $(BUILD)/card.obj
ENGINE      = $(BUILD)/engine.bin
ENGINE_OBJS = $(BUILD)/engstart.obj $(BUILD)/engine32.obj $(BUILD)/convert32.obj &
              $(BUILD)/voice32.obj

# C code that stays resident: no stack checks, and own segments. The main program contains
# physmem.c, too, so the functions need other names.
RES_FLAGS = $(CFLAGS) -s -dDRIVER -nt=RES_TEXT -nc=RES_CODE -nd=RES &
            -dphys_read=res_phys_read -dphys_write=res_phys_write

# The resident part comes first, so that DOS can free the rest.
RES_ORDER = order clname RESIDENT clname RES_CODE clname FAR_DATA &
            clname CODE clname BEGDATA clname DATA clname BSS clname STACK

FLAGS32 = -q -mf -3r -s -zl -ox -w4 -we

.ERASE

all: $(PROBE) $(CATCH) $(VOICE) $(DRIVER) .SYMBOLIC

$(PROBE): $(PROBE_OBJS)
	wcl -q -bcl=dos -ms -k4096 -fe=$@ $(PROBE_OBJS)

$(CATCH): $(CATCH_OBJS)
	wcl -q -bcl=dos -ms -k2048 -fe=$@ $(CATCH_OBJS)

$(VOICE): $(VOICE_OBJS)
	wcl -q -bcl=dos -ms -k4096 -fe=$@ $(VOICE_OBJS)

$(DRIVER): $(DRIVER_OBJS) $(ENGINE)
	wlink option quiet, map=$^*.map, stack=4096 system dos name $^*.tmp &
		$(RES_ORDER) file { $(DRIVER_OBJS) }
	copy /b $^*.tmp + $^:engine.bin $@ >nul
	del $^*.tmp

$(ENGINE): $(ENGINE_OBJS)
	wlink option quiet, offset=0, map=$^*.map, start=_engine_header format raw bin &
		name $@ file { $(ENGINE_OBJS) }

$(BUILD)/engstart.obj: engstart.asm
	@mkdir -p $(BUILD)
	wasm -q -we -fo=$@ -fr=$^*.err engstart.asm

$(BUILD)/engine32.obj: engine.c engine.h convert.h sf2.h voice.h ../src/common.h ../src/card.h
	@mkdir -p $(BUILD)
	wcc386 $(FLAGS32) -fo=$@ -fr=$^*.err engine.c

$(BUILD)/convert32.obj: convert.c convert.h sf2.h voice.h ../src/common.h ../src/card.h
	@mkdir -p $(BUILD)
	wcc386 $(FLAGS32) -fo=$@ -fr=$^*.err convert.c

$(BUILD)/voice32.obj: voice.c voice.h convert.h sf2.h ../src/common.h ../src/card.h
	@mkdir -p $(BUILD)
	wcc386 $(FLAGS32) -fo=$@ -fr=$^*.err voice.c

$(BUILD)/drvres.obj: catch.asm
	@mkdir -p $(BUILD)
	wasm -q -we -dDRIVER -fo=$@ -fr=$^*.err catch.asm

$(BUILD)/drvscan.obj: pmscan.c pmscan.h physmem.h ../src/common.h
	@mkdir -p $(BUILD)
	wcc $(RES_FLAGS) -fo=$@ -fr=$^*.err pmscan.c

$(BUILD)/drvphys.obj: physmem.c physmem.h ../src/common.h
	@mkdir -p $(BUILD)
	wcc $(RES_FLAGS) -fo=$@ -fr=$^*.err physmem.c

$(BUILD)/a2midi.obj: a2midi.c catch.h engine.h pages.h physmem.h pmscan.h sf2.h voice.h xms.h &
                     ../src/common.h ../src/card.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err a2midi.c

$(BUILD)/midvoice.obj: midvoice.c convert.h pages.h physmem.h sf2.h voice.h xms.h ../src/common.h &
                       ../src/card.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err midvoice.c

$(BUILD)/pages.obj: pages.c pages.h physmem.h voice.h ../src/common.h ../src/card.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err pages.c

$(BUILD)/voice.obj: voice.c voice.h convert.h sf2.h ../src/common.h ../src/card.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err voice.c

$(BUILD)/convert.obj: convert.c convert.h sf2.h voice.h ../src/common.h ../src/card.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err convert.c

$(BUILD)/sf2.obj: sf2.c sf2.h ../src/common.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err sf2.c

$(BUILD)/xms.obj: xms.c xms.h ../src/common.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err xms.c

$(BUILD)/midprobe.obj: midprobe.c physmem.h ../src/common.h ../src/card.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err midprobe.c

$(BUILD)/midcatch.obj: midcatch.c catch.h pmscan.h ../src/common.h ../src/card.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err midcatch.c

$(BUILD)/physmem.obj: physmem.c physmem.h ../src/common.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -s -fo=$@ -fr=$^*.err physmem.c

# -s: no stack checks, because it runs on the stack of the resident part
$(BUILD)/pmscan.obj: pmscan.c pmscan.h physmem.h ../src/common.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -s -fo=$@ -fr=$^*.err pmscan.c

$(BUILD)/catch.obj: catch.c catch.h ../src/common.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err catch.c

$(BUILD)/catchres.obj: catch.asm
	@mkdir -p $(BUILD)
	wasm -q -we -fo=$@ -fr=$^*.err catch.asm

$(BUILD)/card.obj: ../src/card.c ../src/common.h ../src/card.h
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err ../src/card.c

test: $(PROBE) $(CATCH) $(VOICE) $(DRIVER) .SYMBOLIC
	python test_midprobe.py $(PROBE)
	python test_midcatch.py $(CATCH)
	python test_midvoice.py $(VOICE)
	python test_a2midi.py $(DRIVER)
