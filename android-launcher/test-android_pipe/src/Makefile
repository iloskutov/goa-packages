#
# An Android program, built with the bare tool chain against link stubs of
# bionic's libc.so (stubs.S), as 'test-android_unwind'
#

TOOL := $(CROSS_DEV_PREFIX)g++

FLAGS := $(lastword $(filter -O%,$(CFLAGS))) -fPIC -nostdlib -Wall -Wextra -Werror

all: test-android_pipe

stub/libc.so: stubs.S
	mkdir -p stub
	$(TOOL) $(FLAGS) -shared -Wl,-soname=libc.so $< -o stub/libc.so

test-android_pipe: start.S main.cc stub/libc.so
	$(TOOL) $(FLAGS) -std=gnu++20 -fno-builtin -fno-exceptions -fno-rtti -pie -Wl,--hash-style=gnu \
	        -Wl,--dynamic-linker=/system/bin/linker64 $^ -o $@

.PHONY: all
