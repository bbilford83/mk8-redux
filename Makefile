# make [ARCH=x64|a64|android]: this PC, Linux handhelds, or Android.
# scripts/compile.sh runs this, in a container for the handhelds and Android.
# make train plays four Grands Prix on this PC; clang then favours what ran the most.
# PGO=0 leaves that out.
ARCH ?= x64
G = build
O = $(G)/$(ARCH)
CFLAGS = -O2 -g1 -std=gnu11 -ffp-contract=off -fno-strict-aliasing -Iruntime -I$(G)/gen
CFLAGS += $(DEFS)
# States hold code addresses and whole stacks, so the program always lies at the
# same place and its stacks have none of the run's own check values.
CFLAGS += -fno-stack-protector
LIBS = -lm -pthread -ldl -no-pie
# Any 64-bit ARM chip: the A35 of the R36S up to phones. TUNE only picks whose timing it's arranged for.
TUNE ?= cortex-a53
ifeq ($(ARCH),a64)
CC = aarch64-linux-gnu-gcc
CFLAGS += -march=armv8-a -mtune=$(TUNE)
# Written code (runtime/written.c) may stand in for any function, so gcc mustn't count on how another uses registers.
GAME_CFLAGS = -fno-ipa-ra
else ifeq ($(ARCH),android)
CC = $(firstword $(wildcard $(ANDROID_NDK_HOME)/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang))
# The app's library, see android/: start.c loads it.
CFLAGS += -march=armv8-a -mtune=cortex-a76 -fPIC -include android/app.h -ffile-prefix-map=$(CURDIR)=.
LIBS = -shared -Wl,-soname,libmk8.so -Wl,-Bsymbolic -Wl,-z,defs -Wl,-z,max-page-size=16384 -lm -ldl -landroid -laaudio
else
CC = gcc
CFLAGS += -mfma -ffile-prefix-map=$(CURDIR)=.
endif
TRAINED = $(wildcard $(G)/train.profdata)
PGO ?= $(if $(TRAINED),1,0)
ifeq ($(ARCH),train)
CC = clang-18
O = $(G)/train
CFLAGS += -ffile-prefix-map=$(CURDIR)=.
CFLAGS += -fprofile-instr-generate
LIBS += -fprofile-instr-generate
else ifeq ($(ARCH)$(PGO),android1)
O = $(G)/android-pgo
CFLAGS += -fprofile-instr-use=$(TRAINED) -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date
endif
GEN = $(patsubst $(G)/gen/%.c,$(O)/%.o,$(wildcard $(G)/gen/*.c))
# GAME=written: without the game's code, which `mk8-redux setup` then writes into written.bin next to image.bin.
ifeq ($(GAME),written)
O := $(O)-written
GEN = $(O)/hand.o $(O)/entries.o $(O)/written/places.o
CFLAGS += -DWRITTEN_ONLY
endif
RUN = $(patsubst runtime/%.c,$(O)/%.o,$(wildcard runtime/*.c))
ifeq ($(ARCH),android)
RUN := $(filter-out $(O)/panel.o,$(RUN)) $(O)/app.o
all: $(O)/mk8 $(O)/libstart.so
$(O)/app.o: android/app.c android/app.h runtime/panel.h
	@mkdir -p $(O)
	$(CC) $(CFLAGS) -Wall -Wextra -c -o $@ $<
$(O)/libstart.so: android/start.c
	@mkdir -p $(O)
	$(CC) -O2 -shared -fPIC -Wl,-soname,libstart.so -Wl,-z,max-page-size=16384 -o $@ $< -ldl -llog
endif
ifneq ($(filter x64 train,$(ARCH)),)
LIBS += -lSDL2 -lEGL -lGLESv2
else ifeq ($(ARCH),android)
LIBS += -lEGL -lGLESv3
else
# The handheld brings these libraries; the container only needs their names.
CFLAGS += -I$(G)/include
STUBS = $(O)/libSDL2-2.0.so.0 $(O)/libEGL.so.1 $(O)/libGLESv2.so.2
endif

$(O)/mk8: $(GEN) $(RUN) $(STUBS)
	$(CC) -o $@ $^ $(LIBS)
$(O)/libSDL2-2.0.so.0: PREFIX = SDL_
$(O)/libEGL.so.1: PREFIX = egl
$(O)/libGLESv2.so.2: PREFIX = gl[A-Z]
$(STUBS): $(O)/render_gl.o $(or $(wildcard $(O)/game.o),$(O)/render_vk.o) $(O)/screen.o $(O)/replay.o
	aarch64-linux-gnu-nm -u $^ | sed -n 's/^ *U \($(PREFIX)[A-Za-z0-9_]*\)$$/void \1(void) {}/p' | sort -u | $(CC) -shared -fPIC -Wl,-soname,$(notdir $@) -x c -o $@ -
# Draws a captured frame over and over; see tests/gpu/replay.c.
$(O)/replay: $(O)/replay.o $(O)/stubs.o $(O)/render_gl.o $(O)/render_vk.o $(O)/shader.o $(O)/texture.o $(O)/mappings.o $(STUBS)
	$(CC) -o $@ $^ $(LIBS)
$(O)/replay.o $(O)/stubs.o: $(O)/%.o: tests/gpu/%.c $(wildcard runtime/*.h)
	@mkdir -p $(O)
	$(CC) $(CFLAGS) -c -o $@ $<
train:
	$(MAKE) ARCH=train
	TRAIN=1 python3 tools/shaders.py m0 m2 s1 s3
	llvm-profdata-18 merge --no-function='native\.c' -o $(G)/train.profdata $(G)/shaders/*/profraw
# Which function each indirect call reaches in three races at once: build/calls.txt, which
# the translator reads to call the usual one directly. Translate again after it.
calls:
	mkdir -p $(G)/calls; ln -sfn ../gen $(G)/calls/gen; ln -sfn ../content $(G)/calls/content
	$(MAKE) G=$(G)/calls DEFS=-DCALL_PROFILE PGO=0 $(G)/calls/x64/mk8
	cd $(G)/calls && for s in 210 270 330; do rm -rf run$$s; mkdir -p run$$s/save; \
		(cd run$$s && HEADLESS=1 SOUND=0 HALF_RATE=0 AUTO=1 MASH=1 SECONDS_MAX=$$s ../x64/mk8 ../../gen/image.bin ../../content save > log 2>&1) & done; wait
	cat $(G)/calls/run210/calls.txt $(G)/calls/run270/calls.txt $(G)/calls/run330/calls.txt > $(G)/calls.txt.part
	mv $(G)/calls.txt.part $(G)/calls.txt
# What the writer without a compiler goes by, from both of the above: numbers by address, no code. RPX: the game's Turbo.rpx.
profile:
	python3 tools/profile.py $(G)/counts.txt
	target/release/mk8-redux profile $(RPX) $(G)/counts.txt $(G)/calls.txt assets/profile.bin
.PHONY: train calls profile
$(O)/%.o: $(G)/gen/%.c $(G)/gen/code.h runtime/ppc.h runtime/locals.h runtime/plain.h
	@mkdir -p $(@D)
	$(GAME_CC) $(CFLAGS) $(GAME_CFLAGS) -g0 -w -c -o $@ $<
# For the handhelds the game's code is made on this PC with clang 18 and the
# races' profile, ten percent faster on the RG DS than the container's gcc 7.5.
# All of it becomes one object, game.o, so short functions also go into callers in other
# files: with the longer profile 11 % more fps at the R36S's speed. The container then only
# makes the rest (make rest). The C library's headers come from the container.
MERGED = render_vk shader texture memory kernel gx2 native mappings sound
GAME_CC = $(CC)
ifeq ($(ARCH)$(findstring clang,$(GAME_CC)),a64clang)
HERE = --target=aarch64-linux-gnu -nostdinc -isystem $(G)/sysroot/gcc/include -isystem $(G)/sysroot/include -mno-outline-atomics -fno-stack-protector -ffile-prefix-map=$(CURDIR)=.
GAME_CFLAGS = $(HERE) $(if $(filter 1,$(PGO)),-fprofile-instr-use=$(TRAINED) -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date) -flto=thin
# So are ours that run the most: 3.6 % fewer cycles in all, 6 to 8 in the two drawing threads.
OURS = $(patsubst %,$(O)/%.o,$(MERGED))
$(OURS): CC = $(GAME_CC)
$(OURS): CFLAGS += $(HERE) -flto=thin
endif
# Nothing but labels: no optimizing, and none may be left out or moved.
$(O)/written/places.o: GAME_CFLAGS := $(filter-out -flto=thin -fprofile-instr-use=%,$(GAME_CFLAGS))
$(O)/game.o: $(GEN) $(OURS)
	ld.lld-18 -m aarch64linux -r --lto-O2 --thinlto-jobs=6 -mllvm -mcpu=$(TUNE) -mllvm -split-machine-functions -o $@ $^
game: $(O)/game.o
rest: $(filter-out $(patsubst %,$(O)/%.o,$(MERGED)),$(RUN)) $(STUBS)
.PHONY: game rest
$(O)/%.o: runtime/%.c $(wildcard runtime/*.h)
	@mkdir -p $(O)
	$(CC) $(CFLAGS) -Wall -Wextra -Wno-type-limits -c -o $@ $<
