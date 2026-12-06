#
# C++ main that calls a Rust static library, std built for Genode
#

RUST_TARGET     := aarch64-unknown-genode
RUST_TARGET_DIR := $(CURDIR)/rs
CARGO           := $(RUST_TOOLCHAIN_DIR)/bin/cargo
CARGO_ENV       := RUSTC=$(RUST_TOOLCHAIN_DIR)/bin/rustc RUSTC_BOOTSTRAP=1 \
                   CARGO_HOME=$(CURDIR)/cargo_home \
                   RUST_TARGET_PATH=$(RUST_TARGET_DIR) RUSTFLAGS="-Zunstable-options" \
                   RUST_LIBC_UNSTABLE_FREEBSD_VERSION=12 RUST_STD_FREEBSD_12_ABI=1

# the optimization level of the build (Goa's CFLAGS), else opt-level 3
OLEVEL := $(lastword $(filter -O%,$(CFLAGS)))
ifneq ($(OLEVEL),)
CARGO_ENV += CARGO_PROFILE_RELEASE_OPT_LEVEL=$(subst g,1,$(patsubst -O%,%,$(OLEVEL)))
endif

RUST_LIB := rs/target/$(RUST_TARGET)/release/libtest_rust.a

all: test-rust

$(RUST_LIB): rs/src/lib.rs rs/Cargo.toml
	cd rs && $(CARGO_ENV) $(CARGO) build --release --offline \
	   --target $(RUST_TARGET) -Z build-std=std,panic_abort

test-rust: main.cc rust_genode_shim.c $(RUST_LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c rust_genode_shim.c -o rust_genode_shim.o
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) main.cc rust_genode_shim.o $(RUST_LIB) -o $@
