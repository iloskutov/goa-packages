#
# CoMaps for Genode, built by its CMake files with the Genode tool chain
# and ninja
#
# Goa provides CC, CXX (the Genode tool chain with the link spec of the used
# APIs), CPPFLAGS (their include paths), and PKG_CONFIG_PATH.
#

PRJ_SRC    := $(realpath $(dir $(realpath $(firstword $(MAKEFILE_LIST))))../src)
COMAPS_DIR := $(PRJ_SRC)/upstream
GENODE_DIR := $(PRJ_SRC)/genode
BUILD_DIR  := $(CURDIR)/cmake

NINJA_TARGETS ?= comaps
NINJA_ARGS    ?= -k 0

# the include paths of the libraries with pkg-config files
PC_CFLAGS := $(shell pkg-config --cflags freetype2)

GENODE_CPPFLAGS := $(CPPFLAGS) $(PC_CFLAGS)

CMAKE_ARGS := -G Ninja \
              -DCMAKE_TOOLCHAIN_FILE=$(GENODE_DIR)/Genode.toolchain.cmake \
              -DCMAKE_BUILD_TYPE=Release \
              "-DGENODE_CC=$(CC)" \
              "-DGENODE_CXX=$(CXX)" \
              "-DGENODE_CPPFLAGS=$(GENODE_CPPFLAGS)" \
              -DSKIP_TESTS=ON \
              -DSKIP_TOOLS=ON \
              -DSKIP_QT_GUI=ON \
              -DUSE_CCACHE=OFF \
              -DCMAKE_UNITY_BUILD=ON

all: $(BUILD_DIR)/.configured
	ninja -C $(BUILD_DIR) $(NINJA_ARGS) $(NINJA_TARGETS)
	cp $(BUILD_DIR)/comaps $(BUILD_DIR)/genode/app/comaps_app.lib.so $(CURDIR)/

# configure anew when the arguments change
$(BUILD_DIR)/.configured: $(BUILD_DIR)/.cmake_args
	cmake -S $(COMAPS_DIR) -B $(BUILD_DIR) $(CMAKE_ARGS)
	touch $@

$(BUILD_DIR)/.cmake_args: FORCE
	@mkdir -p $(BUILD_DIR)
	@echo '$(CMAKE_ARGS)' > $@.new
	@if cmp -s $@ $@.new; then rm $@.new; else mv $@.new $@; fi

.PHONY: all FORCE
