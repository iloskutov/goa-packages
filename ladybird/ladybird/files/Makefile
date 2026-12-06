#
# Ladybird for Genode, built by Ladybird's CMake files with clang and ninja,
# its Rust crates by cargo with Rust's std built for Genode
#
# Goa provides CC, CXX (the Genode tool chain with the link spec of the used
# APIs), CPPFLAGS (their include paths), and RUST_TOOLCHAIN_DIR (the rustup
# toolchain of the config variable 'rust_toolchain').
#

PRJ_SRC      := $(realpath $(dir $(realpath $(firstword $(MAKEFILE_LIST))))../src)
LADYBIRD_DIR := $(PRJ_SRC)/ladybird
GENODE_DIR   := $(PRJ_SRC)/genode
VENDOR_DIR   := $(PRJ_SRC)/rust-vendor
BUILD_DIR    := $(CURDIR)/lagom

NINJA_TARGETS ?=

#
# The include paths of the APIs, at paths without their versions, so that a
# new version of an API does not change the command lines of all objects
#
API_INC_DIRS := $(foreach f,$(CPPFLAGS),$(if $(and $(filter -I%,$(f)),$(findstring /api/,$(f))),$(patsubst -I%,%,$(f))))

API_SED_ROOT   := sed -E 's|(.*/api/[^/]+/[^/]+).*|\1|'
API_SED_STABLE := sed -E 's|.*/api/([^/]+)/[^/]+(/.*)?$$|$(CURDIR)/api/\1\2|'
API_SED_NAME   := sed -E 's|.*/api/([^/]+)/.*|\1|'

GENODE_INCLUDE_DIRS := $(shell for d in $(API_INC_DIRS); do echo $$d | $(API_SED_STABLE); done)

#
# Headers in front of those of the APIs:
#
# - machine/_types.h of the libc with uint64_t as unsigned long, the type of
#   the compiler's __UINT64_TYPE__ and of AK's u64, as on other 64-bit ARM
#   systems (Genode's libc has unsigned long long, which makes the signatures
#   of Ladybird's C++ and the FFI headers of its Rust crates disagree)
# - math.h and stdlib.h of libstdc++'s C compatibility headers, which put the
#   overloads of <cmath> and <cstdlib> (abs, isnan, sin for float, ...) into
#   the global namespace, as Ladybird expects from Linux
#
OVERRIDE_DIR  := $(CURDIR)/genode_override
LIBC_TYPES_H  := $(firstword $(wildcard $(addsuffix /machine/_types.h,$(filter %/libc,$(API_INC_DIRS)))))
STDCXX_COMPAT := $(firstword $(wildcard $(addsuffix /c_compatibility,$(filter %/include/stdcxx,$(API_INC_DIRS)))))

# Goa's CPPFLAGS without GCC's own include directory, clang brings its own
GENODE_CPPFLAGS_LIST := $(filter-out -I%,$(CPPFLAGS)) -isystem $(OVERRIDE_DIR) \
                        $(addprefix -isystem ,$(GENODE_INCLUDE_DIRS))

#
# The flags are in a response file, so that the command lines of the objects
# stay the same when an API is added: only what fails to compile without it
# is compiled anew.
#
CPPFLAGS_RSP    := $(CURDIR)/genode_cppflags.rsp
GENODE_CPPFLAGS := @$(CPPFLAGS_RSP)

RUST_TARGET := aarch64-unknown-genode

empty :=
space := $(empty) $(empty)
semicolon := ;

# clang of the host, in the sandbox of Goa not in the PATH
LLVM_BIN ?= $(lastword $(sort $(wildcard /usr/lib/llvm/*/bin)))

export PATH := $(RUST_TOOLCHAIN_DIR)/bin:$(LLVM_BIN):$(PATH)
export RUSTC_BOOTSTRAP := 1
export RUST_TARGET_PATH := $(GENODE_DIR)/rust
export CARGO_HOME := $(CURDIR)/cargo_home
export CARGO_NET_OFFLINE := true
export RUST_LIBC_UNSTABLE_FREEBSD_VERSION := 12
export RUST_STD_FREEBSD_12_ABI := 1
CLANG_RESOURCE_DIR := $(shell $(LLVM_BIN)/clang -print-resource-dir)

# the optimization level of the build (Goa's CFLAGS), for CMake's Release
# (else -O3) and for cargo's release profile (else opt-level 3)
OLEVEL := $(lastword $(filter -O%,$(CFLAGS)))
ifneq ($(OLEVEL),)
export CARGO_PROFILE_RELEASE_OPT_LEVEL := $(subst g,1,$(patsubst -O%,%,$(OLEVEL)))
endif

export CFLAGS_aarch64_unknown_genode := --target=aarch64-none-elf -femulated-tls -fPIC $(GENODE_CPPFLAGS) -isystem $(CLANG_RESOURCE_DIR)/include
export CXXFLAGS_aarch64_unknown_genode := $(CFLAGS_aarch64_unknown_genode)

CMAKE_ARGS := -G Ninja \
              -DGENODE=1 \
              -DGENODE_LLVM_BIN=$(LLVM_BIN) \
              -DGENODE_CLANG_RESOURCE_DIR=$(CLANG_RESOURCE_DIR) \
              -DCMAKE_TOOLCHAIN_FILE=$(GENODE_DIR)/cmake/Genode.toolchain.cmake \
              -DCMAKE_BUILD_TYPE=Release \
              "-DCMAKE_C_FLAGS_RELEASE=$(OLEVEL) -DNDEBUG" \
              "-DCMAKE_CXX_FLAGS_RELEASE=$(OLEVEL) -DNDEBUG" \
              "-DGENODE_CPPFLAGS=$(GENODE_CPPFLAGS)" \
              "-DGENODE_INCLUDE_DIRS=$(subst $(space),$(semicolon),$(GENODE_INCLUDE_DIRS))" \
              "-DGENODE_LINK_CC=$(CC)" \
              "-DGENODE_LINK_CXX=$(CXX)" \
              -DRUST_TARGET_TRIPLE=$(RUST_TARGET) \
              -DBUILD_TESTING=OFF \
              -DLADYBIRD_CACHE_DIR=$(PRJ_SRC)/caches \
              -DHSTS_PRELOAD_PATH=$(PRJ_SRC)/caches/HSTSPreload \
              -DENABLE_NETWORK_DOWNLOADS=OFF \
              -DLADYBIRD_ENABLE_CCACHE=OFF \
              -DLADYBIRD_ENABLE_UPDATE_CHECK=OFF \
              -DLADYBIRD_ENABLE_CPPTRACE=OFF \
              -DENABLE_INSTALL_HEADERS=OFF \
              -DENABLE_INSTALL_FREEDESKTOP_FILES=OFF \
              -DENABLE_JS_JIT=OFF \
              -DENABLE_COMPILETIME_FORMAT_CHECK=OFF

#
# The artifacts in 'install': the browser and Ladybird's shared libraries,
# without the static libraries of the build
#
INSTALL_DIR := $(CURDIR)/install

all: $(BUILD_DIR)/.configured cppflags_rsp api_links
	ninja -C $(BUILD_DIR) $(NINJA_TARGETS)
	@rm -rf $(INSTALL_DIR) && mkdir -p $(INSTALL_DIR)
	@cp $(BUILD_DIR)/bin/ladybird $(BUILD_DIR)/lib/*.so $(INSTALL_DIR)/

api_links:
	@mkdir -p $(CURDIR)/api
	@for d in $(sort $(API_INC_DIRS)); do \
	  ln -sfn $$(echo $$d | $(API_SED_ROOT)) $(CURDIR)/api/$$(echo $$d | $(API_SED_NAME)); done

$(CARGO_HOME)/config.toml:
	mkdir -p $(CARGO_HOME)
	printf '[source.crates-io]\nreplace-with = "vendored"\n\n[source.vendored]\ndirectory = "%s"\n\n[net]\noffline = true\n' $(VENDOR_DIR) > $@

override_headers:
	@mkdir -p $(OVERRIDE_DIR)/machine
	@sed 's/^typedef[[:space:]]*unsigned long long[[:space:]]*__uint64_t;/typedef unsigned long __uint64_t;/' \
	     $(LIBC_TYPES_H) > $(OVERRIDE_DIR)/machine/_types.h.new
	@if cmp -s $(OVERRIDE_DIR)/machine/_types.h $(OVERRIDE_DIR)/machine/_types.h.new; then \
	   rm $(OVERRIDE_DIR)/machine/_types.h.new; else \
	   mv $(OVERRIDE_DIR)/machine/_types.h.new $(OVERRIDE_DIR)/machine/_types.h; fi
	@ln -sfn $(STDCXX_COMPAT)/math.h   $(OVERRIDE_DIR)/math.h
	@ln -sfn $(STDCXX_COMPAT)/stdlib.h $(OVERRIDE_DIR)/stdlib.h

cppflags_rsp: override_headers
	@echo '$(GENODE_CPPFLAGS_LIST)' > $(CPPFLAGS_RSP).new
	@if cmp -s $(CPPFLAGS_RSP) $(CPPFLAGS_RSP).new; then rm $(CPPFLAGS_RSP).new; else mv $(CPPFLAGS_RSP).new $(CPPFLAGS_RSP); fi

# configure anew when the flags change
$(BUILD_DIR)/.configured: $(BUILD_DIR)/.cmake_args $(CARGO_HOME)/config.toml api_links cppflags_rsp
	cmake -S $(LADYBIRD_DIR) -B $(BUILD_DIR) $(CMAKE_ARGS)
	touch $@

$(BUILD_DIR)/.cmake_args: FORCE
	@mkdir -p $(BUILD_DIR)
	@echo '$(CMAKE_ARGS)' > $@.new
	@if cmp -s $@ $@.new; then rm $@.new; else mv $@.new $@; fi

.PHONY: all api_links cppflags_rsp override_headers FORCE
