# carm - Ruby AOT compiler (Raicho backend)
CC     ?= cc
BUILD  := build

PRISM_SRCS := $(wildcard third_party/prism/src/*.c)
PRISM_OBJS := $(PRISM_SRCS:third_party/prism/src/%.c=$(BUILD)/obj/prism/%.o)
CARM_SRCS  := $(wildcard src/*.c)
CARM_OBJS  := $(CARM_SRCS:src/%.c=$(BUILD)/obj/carm/%.o)

PRISM_CFLAGS := -std=c99 -O2 -fvisibility=hidden -w -Ithird_party/prism/include
CARM_CFLAGS  := -std=c11 -O2 -Wall -Wextra -Wpedantic -D_POSIX_C_SOURCE=200809L -Ithird_party/prism/include

RT_SRCS := runtime/src/platform_posix.c runtime/src/gc.c runtime/src/object.c runtime/src/hash.c runtime/src/methods.c runtime/src/classes.c
RT_OBJS := $(RT_SRCS:runtime/src/%.c=$(BUILD)/obj/rt/%.o)

all: $(BUILD)/carm $(BUILD)/raicho $(BUILD)/rcc $(BUILD)/libcarmrt.a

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
$(BUILD)/rcc: vendor/rcc/Makefile
	$(MAKE) -C vendor/rcc
	@mkdir -p $(BUILD)
	cp vendor/rcc/build/rcc $@

vendor/rcc/Makefile:
	git submodule update --init --recursive vendor/rcc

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
