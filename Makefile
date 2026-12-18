# carm - Ruby AOT compiler (Raicho backend)
CC     ?= cc
BUILD  := build

PRISM_SRCS := $(wildcard third_party/prism/src/*.c)
PRISM_OBJS := $(PRISM_SRCS:third_party/prism/src/%.c=$(BUILD)/obj/prism/%.o)
CARM_SRCS  := $(wildcard src/*.c)
CARM_OBJS  := $(CARM_SRCS:src/%.c=$(BUILD)/obj/carm/%.o)

PRISM_CFLAGS := -std=c99 -O2 -fvisibility=hidden -w -Ithird_party/prism/include
CARM_CFLAGS  := -std=c11 -O2 -Wall -Wextra -Wpedantic -D_POSIX_C_SOURCE=200809L -Ithird_party/prism/include

all: $(BUILD)/carm $(BUILD)/raicho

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

check: all
	sh tests/run.sh

clean:
	rm -rf $(BUILD)

.PHONY: all check clean
-include $(CARM_OBJS:.o=.d)
