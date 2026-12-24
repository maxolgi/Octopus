# VCV Rack plugin for the Octopus engine.
#
# Usage:
#   make            # build plugin.so (fetches/builds ../build/liboctopus.a first)
#   make install    # install into the Rack user plugins dir
#   make dist       # package .vcvplugin
#
# RACK_DIR defaults to the vendored Linux SDK; override to build against
# another SDK copy:
#   make RACK_DIR=/path/to/Rack-SDK

RACK_DIR ?= vendor/Rack-SDK

SOURCES += src/plugin.cpp
SOURCES += src/OctopusEngine.cpp
SOURCES += src/OctopusModule.cpp
SOURCES += src/OctopusWidget.cpp

# The C engine (single firmware TU) — built by the repo root Makefile.
../build/liboctopus.a:
	$(MAKE) -C .. build/liboctopus.a

# Independent engine instances: byte-identical DSO copies of the engine.
# The plugin dlopens each with RTLD_LOCAL — distinct paths give distinct
# handles, so every instance owns its own firmware globals.
ENGINE_SOS := engines/engine1.so engines/engine2.so engines/engine3.so engines/engine4.so

LDFLAGS += -lpthread -ldl
FLAGS += -I../include

DISTRIBUTABLES += engines

include $(RACK_DIR)/plugin.mk

# Distinct paths = distinct dlopen handles = independent engine state.
# --whole-archive: no object on the link line references the engine's
# symbols, so without it the linker would pull nothing from the archive.
$(ENGINE_SOS): engines/engine%.so: ../build/liboctopus.a
	@mkdir -p engines
	$(CC) $(CFLAGS) -shared -o $@ -Wl,--whole-archive ../build/liboctopus.a -Wl,--no-whole-archive -lasound -lpthread -lm

$(TARGET): $(ENGINE_SOS)

# Multi-instance proof: two dlopen'd engines, drive only A, assert A
# plays and B stays silent. Run from rack/ (DSO paths are relative).
.PHONY: multi-test
multi-test: build/multi_test $(ENGINE_SOS)
	./build/multi_test

build/multi_test: tests/multi_test.c
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< -ldl -lpthread

# Smoke test: resolve plugin.so against the vendored libRack (RTLD_NOW).
# LD_LIBRARY_PATH stands in for Rack's /tmp/Rack2 symlink.
.PHONY: dltest
dltest: build/dltest $(TARGET)
	LD_LIBRARY_PATH=$(abspath $(RACK_DIR)) ./build/dltest $(abspath $(RACK_DIR)/libRack.so) $(abspath $(TARGET))

build/dltest: tests/dltest.c
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< -ldl
