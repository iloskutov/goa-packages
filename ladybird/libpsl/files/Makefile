#
# libpsl as the shared library libpsl.lib.so with the built-in public suffix
# list. Goa provides CC, CPPFLAGS, and CFLAGS.
#

SRC := libpsl/src/psl.c libpsl/src/lookup_string_in_fixed_set.c
OBJ := $(addprefix obj/,$(notdir $(SRC:.c=.o)))

all: libpsl.lib.so include/libpsl.h

obj/%.o: libpsl/src/%.c config.h libpsl/src/suffixes_dafsa.h
	@mkdir -p obj
	$(CC) -I. -Ilibpsl/include -DHAVE_CONFIG_H -DBUILDING_PSL -DPSL_DISTFILE='""' \
	      -fvisibility=hidden $(CPPFLAGS) $(CFLAGS) -c $< -o $@

libpsl.lib.so: $(OBJ)
	$(CC) -shared -Wl,-soname=$@ $(OBJ) -o $@

include/libpsl.h: libpsl/include/libpsl.h
	@mkdir -p include
	cp $< $@
