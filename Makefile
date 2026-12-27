# Convenience wrapper around the CMake build.
#
# The real build is managed by CMake (see CMakeLists.txt); this Makefile only
# provides the familiar `make`, `make test`, `make clean` entry points.

BUILD  ?= build
CMAKE  ?= cmake

# Optional directory with pre-downloaded third-party source archives
# (libsolv, rpm, libpgpr, librepo).  Pass it as DEPS_SRC=... or export
# RPMB_DEPS_SRC_DIR; without it a complete ../deps-src next to the build
# tree is used when present.
DEPS_SRC ?= $(RPMB_DEPS_SRC_DIR)

CMAKE_ARGS :=
ifneq ($(strip $(DEPS_SRC)),)
CMAKE_ARGS += -DRPMB_DEPS_SRC_DIR=$(abspath $(DEPS_SRC))
endif

.PHONY: all build test clean distclean reconfig

all: build

build:
	$(CMAKE) -S . -B $(BUILD) $(CMAKE_ARGS)
	$(CMAKE) --build $(BUILD) -j

test: build
	ctest --test-dir $(BUILD) --output-on-failure

reconfig:
	$(CMAKE) -S . -B $(BUILD) $(CMAKE_ARGS)

# Keep <build>/src, the default third-party source download cache, so the next
# build does not have to fetch the archives again.
clean:
	if [ -d "$(BUILD)/src" ]; then \
		find "$(BUILD)" -mindepth 1 -maxdepth 1 ! -name src \
			-exec rm -rf -- {} +; \
	else \
		rm -rf -- "$(BUILD)"; \
	fi

# Remove the whole build tree, including downloaded source archives.
distclean:
	rm -rf -- "$(BUILD)"
