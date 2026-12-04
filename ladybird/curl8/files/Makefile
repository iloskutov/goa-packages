#
# libcurl as the shared library libcurl8.lib.so. Goa provides CC, CPPFLAGS
# (with the include paths of the used APIs), and CFLAGS.
#
# The configuration is curl/lib/curl_config.h, the sources are those of
# curl's lib/Makefile.inc.
#

include curl/lib/Makefile.inc

OBJ := $(addprefix obj/,$(CSOURCES:.c=.o))

all: libcurl8.lib.so include/curl

obj/%.o: curl/lib/%.c curl/lib/curl_config.h
	@mkdir -p $(dir $@)
	$(CC) -Icurl/include -Icurl/lib -DHAVE_CONFIG_H -DBUILDING_LIBCURL \
	      -DCURL_HIDDEN_SYMBOLS -fvisibility=hidden \
	      $(CPPFLAGS) $(CFLAGS) -c $< -o $@

libcurl8.lib.so: $(OBJ)
	$(file >obj/libcurl.rsp,$(OBJ))
	$(CC) -shared -Wl,-soname=$@ @obj/libcurl.rsp \
	      -l:libssl3.lib.so -l:libcrypto3.lib.so -l:zlib.lib.so -l:libpsl.lib.so -o $@

# the public headers for the API archive
include/curl: $(wildcard curl/include/curl/*.h)
	@mkdir -p $@
	cp $^ $@/
