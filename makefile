# Makefile for Open Watcom (wmake), builds build/a2conf.exe for DOS.
#
# Set up the compiler first, for example with C:\WATCOM\owsetenv.bat, then:
#   wmake          build the program
#   wmake test     run it against a simulated card (needs Python and unicorn)
#   wmake release  build all programs and pack them into build/a2dos10.zip (needs Python)
#   wmake clean    delete the build folder

!ifndef %WATCOM
!error WATCOM is not set. Run owsetenv.bat from your Open Watcom folder first.
!endif

# 16-bit DOS, small memory model, 386 or later, all warnings are errors
CFLAGS = -q -bt=dos -ms -3 -ox -w4 -we

# Everything that is built goes here
BUILD = build

EXE  = $(BUILD)/a2conf.exe
OBJS = $(BUILD)/main.obj $(BUILD)/card.obj $(BUILD)/dsp.obj

# After an error, delete the unfinished file without asking
.ERASE

all: $(EXE) .SYMBOLIC

$(EXE): $(OBJS)
	wcl -q -bcl=dos -ms -k4096 -fe=$@ $(OBJS)

$(BUILD)/main.obj: src/main.c src/common.h src/card.h src/dsp.h
$(BUILD)/card.obj: src/card.c src/common.h src/card.h
$(BUILD)/dsp.obj:  src/dsp.c  src/common.h src/card.h src/dsp.h

.c: src
.c.obj:
	@mkdir -p $(BUILD)
	wcc $(CFLAGS) -fo=$@ -fr=$^*.err $[@

test: $(EXE) .SYMBOLIC
	python test/test_a2conf.py $(EXE)

release: $(EXE) .SYMBOLIC
	cd midi
	wmake -h
	cd ..
	python release/make_zip.py $(BUILD) $(BUILD)/a2dos10.zip

clean: .SYMBOLIC
	rm -rf $(BUILD)
