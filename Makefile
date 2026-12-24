# carm - Ruby AOT compiler (Raicho backend)
CC     ?= cc
BUILD  := build

PRISM_SRCS := $(wildcard third_party/prism/src/*.c)
PRISM_OBJS := $(PRISM_SRCS:third_party/prism/src/%.c=$(BUILD)/obj/prism/%.o)
CARM_SRCS  := $(wildcard src/*.c)
CARM_OBJS  := $(CARM_SRCS:src/%.c=$(BUILD)/obj/carm/%.o)

PRISM_CFLAGS := -std=c99 -O2 -fvisibility=hidden -w -Ithird_party/prism/include
CARM_CFLAGS  := -std=c11 -O2 -Wall -Wextra -Wpedantic -D_POSIX_C_SOURCE=200809L -Ithird_party/prism/include

RT_SRCS := runtime/src/platform_libc.c runtime/src/gc.c runtime/src/object.c runtime/src/hash.c runtime/src/methods.c runtime/src/classes.c
RT_OBJS := $(RT_SRCS:runtime/src/%.c=$(BUILD)/obj/rt/%.o)

# The runtime also as Raicho IR: the "native" linker links it with the program using rcc alone (no system C compiler).
# Windows executables get rt_write / rt_exit from Raicho's linker, so the platform layer is left out there.
RT_IR     := $(RT_SRCS:runtime/src/%.c=$(BUILD)/rt/%.rchb)
RT_IR_WIN := $(filter-out $(BUILD)/rt-windows/platform_libc.rchb,$(RT_SRCS:runtime/src/%.c=$(BUILD)/rt-windows/%.rchb))

all: $(BUILD)/carm $(BUILD)/raicho $(BUILD)/rcc $(BUILD)/libc.a $(BUILD)/libcarmrt.a $(RT_IR) $(RT_IR_WIN)

$(BUILD)/carm: $(CARM_OBJS) $(BUILD)/libprism.a
	$(CC) $(CARM_OBJS) $(BUILD)/libprism.a -o $@

$(BUILD)/libprism.a: $(PRISM_OBJS)
	ar rcs $@ $^

$(BUILD)/obj/prism/%.o: third_party/prism/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(PRISM_CFLAGS) -c $< -o $@

$(BUILD)/obj/carm/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CARM_CFLAGS) -MMD -MP -c $< -o $@

# The backend lives in the vendor/raicho submodule; carm drives its CLI.
$(BUILD)/raicho: vendor/raicho/Makefile
	$(MAKE) -C vendor/raicho build/raicho
	@mkdir -p $(BUILD)
	cp vendor/raicho/build/raicho $@

vendor/raicho/Makefile:
	git submodule update --init --recursive vendor/raicho

# rcc (C compiler on the Raicho backend) builds the runtime library.
# It is built from a patched copy, so the submodule itself stays clean (see patches/).
RCC_SRC   := $(BUILD)/rcc-src
RCC_PATCH := patches/rcc-builder-order.patch

$(BUILD)/rcc: vendor/rcc/Makefile $(RCC_PATCH)
	rm -rf $(RCC_SRC)
	@mkdir -p $(BUILD)
	cp -R vendor/rcc $(RCC_SRC)
	rm -rf $(RCC_SRC)/build $(RCC_SRC)/third_party/raicho/build
	patch -s -p1 -d $(RCC_SRC) < $(RCC_PATCH)
	$(MAKE) -C $(RCC_SRC)
	cp $(RCC_SRC)/build/rcc $@

# rcc's own C library (x86-64 Linux), used with -frcc-libc; it has to sit next to the rcc binary
$(BUILD)/libc.a: $(BUILD)/rcc
	cp $(RCC_SRC)/build/libc*.a $(BUILD)/

vendor/rcc/Makefile:
	git submodule update --init --recursive vendor/rcc

$(BUILD)/rt/%.rchb: runtime/src/%.c $(BUILD)/rcc $(wildcard runtime/include/*.h)
	@mkdir -p $(dir $@)
	$(BUILD)/rcc -frcc-libc -emit-rchb -O2 -Iruntime/include $< -o $@

$(BUILD)/rt-windows/%.rchb: runtime/src/%.c $(BUILD)/rcc $(wildcard runtime/include/*.h)
	@mkdir -p $(dir $@)
	$(BUILD)/rcc -target x86_64-windows -emit-rchb -O2 -Iruntime/include $< -o $@

$(BUILD)/obj/rt/%.o: runtime/src/%.c $(BUILD)/rcc $(wildcard runtime/include/*.h)
	@mkdir -p $(dir $@)
	$(BUILD)/rcc -c -O2 -Iruntime/include $< -o $@

$(BUILD)/libcarmrt.a: $(RT_OBJS)
	rm -f $@
	ar rcs $@ $^

check: all
	sh tests/run.sh

clean:
	rm -rf $(BUILD)

.PHONY: all check clean
-include $(CARM_OBJS:.o=.d)
