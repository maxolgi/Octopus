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

OBJECTS += ../build/liboctopus.a
LDFLAGS += -lasound -lpthread -lm
FLAGS += -I../include

DISTRIBUTABLES +=

include $(RACK_DIR)/plugin.mk

# Smoke test: resolve plugin.so against the vendored libRack (RTLD_NOW).
# LD_LIBRARY_PATH stands in for Rack's /tmp/Rack2 symlink.
.PHONY: dltest
dltest: build/dltest $(TARGET)
	LD_LIBRARY_PATH=$(abspath $(RACK_DIR)) ./build/dltest $(abspath $(RACK_DIR)/libRack.so) $(abspath $(TARGET))

build/dltest: tests/dltest.c
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< -ldl
