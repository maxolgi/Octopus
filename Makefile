# octopus-linux — Genoqs Octopus Linux port
#
# Usage:
#   make              # build standalone engine (build/octopus) + static lib (build/liboctopus.a)
#   make clean

CC = gcc
AR = ar

CFLAGS = -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable \
         -std=gnu89 -Wno-implicit-int -Wno-int-conversion \
         -O2 -g -U_FORTIFY_SOURCE -fPIC \
        -I include \
        -I firmware/OCT_OS \
        -I firmware/OCT_OS/_OCT_global \
        -I firmware/OCT_OS/_OCT_objects \
        -I firmware/OCT_OS/_OCT_Player \
        -I firmware/OCT_OS/_OCT_Viewer \
        -I firmware/OCT_OS/_OCT_exe_keys \
        -I firmware/OCT_OS/_OCT_exe_rots \
        -I firmware/OCT_OS/_OCT_init \
        -I firmware/OCT_OS/_OCT_interrupts

LDLIBS = -lasound -lpthread -lm

# Engine core — engine.c is the single TU that includes all firmware sources.
# engine_main.c is the standalone entry point (not part of the static lib,
# which is linked into the Rust GUI/CLI binaries that provide their own main).
ENGINE_SRCS = src/engine.c \
              src/hal_linux.c \
              src/midi_alsa.c \
              src/osc_server.c \
              src/osc_render.c

ENGINE_OBJS = $(ENGINE_SRCS:.c=.o)
ENGINE_DEPS = $(ENGINE_OBJS:.o=.d) src/engine_main.d
TEST_DEPS = build/test_tap.d build/test_midi_input.d build/test_virtual_midi.d build/test_state.d build/bench_realtime.d
TEST_ENGINE_OBJS = $(filter-out src/engine.o,$(ENGINE_OBJS))

all: build/octopus build/liboctopus.a

build/liboctopus.a: $(ENGINE_OBJS)
	@mkdir -p build
	$(AR) rcs $@ $(ENGINE_OBJS)

build/octopus: src/engine_main.o build/liboctopus.a
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ src/engine_main.o build/liboctopus.a $(LDLIBS)

# Suppress quoted-include current-directory lookup for the firmware TU so
# include/show_hwdriver.h replaces the hardware driver with the host renderer.
# -iquote cannot replace -I-: it does not suppress the includer-directory
# search, so the firmware's own show_hwdriver.h would win and its
# VIEWER_show_MIR would collide with osc_render.c's at link time.
src/engine.o: src/engine.c
	$(CC) -I- $(CFLAGS) -MMD -MP -c -o $@ $<

%.o: %.c
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

-include $(ENGINE_DEPS) $(TEST_DEPS)

# In-process hosted-API test (MIDI tap + frame callback paths)
build/test_tap: tests/test_tap.c build/liboctopus.a
	@mkdir -p build
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/test_tap.c build/liboctopus.a $(LDLIBS)

test-tap: build/test_tap
	./build/test_tap

build/test_midi_input: tests/test_midi_input.c build/liboctopus.a
	@mkdir -p build
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/test_midi_input.c build/liboctopus.a $(LDLIBS)

test-midi-input: build/test_midi_input
	./build/test_midi_input

build/test_virtual_midi: tests/test_virtual_midi.c src/engine.c $(TEST_ENGINE_OBJS)
	@mkdir -p build
	$(CC) -I- $(CFLAGS) -MMD -MP -o $@ tests/test_virtual_midi.c $(TEST_ENGINE_OBJS) $(LDLIBS)

test-virtual-midi: build/test_virtual_midi
	./build/test_virtual_midi

build/test_state: tests/test_state.c src/engine.c $(TEST_ENGINE_OBJS)
	@mkdir -p build
	$(CC) -I- $(CFLAGS) -MMD -MP -o $@ tests/test_state.c $(TEST_ENGINE_OBJS) $(LDLIBS)

test-state: build/test_state
	./build/test_state

build/bench_realtime: tests/bench_realtime.c build/liboctopus.a
	@mkdir -p build
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/bench_realtime.c build/liboctopus.a $(LDLIBS)

bench-realtime: build/bench_realtime
	./build/bench_realtime

clean:
	rm -f $(ENGINE_OBJS) src/engine_main.o $(ENGINE_DEPS) $(TEST_DEPS) build/octopus build/liboctopus.a build/test_tap build/test_midi_input build/test_virtual_midi build/test_state build/bench_realtime

.PHONY: clean test-tap test-midi-input test-virtual-midi test-state bench-realtime
