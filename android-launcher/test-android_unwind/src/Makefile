#
# The test is an Android program, not a Genode one: it is built with the
# bare tool chain, without Genode's specs, against the link stubs of
# bionic's libc.so and of libc++.so (stubs.S). '--eh-frame-hdr' gives the
# PT_GNU_EH_FRAME segment by which the unwinder finds the program's tables,
# the loader looks up symbols by DT_GNU_HASH only.
#

TOOL := $(CROSS_DEV_PREFIX)g++

FLAGS := $(lastword $(filter -O%,$(CFLAGS))) -fPIC -nostdlib -Wall -Wextra -Werror

all: test-android_unwind

stub/libc.so stub/libc++.so: stubs.S
	mkdir -p stub
	$(TOOL) $(FLAGS) -shared -Wl,-soname=libc.so $< -o stub/libc.so
	$(TOOL) $(FLAGS) -shared -Wl,-soname=libc++.so -DLIBCXX $< -o stub/libc++.so

test-android_unwind: start.S main.cc stub/libc.so stub/libc++.so
	$(TOOL) $(FLAGS) -std=gnu++20 -pie -Wl,--eh-frame-hdr -Wl,--hash-style=gnu \
	        -Wl,--dynamic-linker=/system/bin/linker64 $^ -o $@

.PHONY: all
