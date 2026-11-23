# Convenience wrapper around the CMake build.
#
# The real build is managed by CMake (see CMakeLists.txt); this Makefile only
# provides the familiar `make`, `make test`, `make clean` entry points.

BUILD  ?= build
CMAKE  ?= cmake

.PHONY: all build test clean reconfig

all: build

build:
	$(CMAKE) -S . -B $(BUILD)
	$(CMAKE) --build $(BUILD) -j

test: build
	ctest --test-dir $(BUILD) --output-on-failure

reconfig:
	$(CMAKE) -S . -B $(BUILD)

clean:
	rm -rf $(BUILD)
