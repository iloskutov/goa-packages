#
# libcrypto and libssl of OpenSSL as the shared libraries libcrypto3.lib.so
# and libssl3.lib.so. Goa provides CC, CPPFLAGS, and CFLAGS.
#
# The objects and their flags are those of OpenSSL's own Makefile for the
# configuration of 'tool/generate' (openssl.mk), the assembly is generated
# from the perlasm scripts here.
#

all: libcrypto3.lib.so libssl3.lib.so include/openssl

include openssl.mk

OSSL_CPPFLAGS := -DL_ENDIAN -DOPENSSL_PIC -D_THREAD_SAFE -D_REENTRANT \
                 -DOPENSSL_BUILDING_OPENSSL -DNDEBUG \
                 -DOPENSSLDIR='"/etc/ssl"' \
                 -DENGINESDIR='"/etc/ssl/engines-3"' \
                 -DMODULESDIR='"/etc/ssl/ossl-modules"'

# the public headers for the API archive, without their templates
include/openssl: $(wildcard openssl/include/openssl/*.h)
	@mkdir -p $@
	cp $^ $@/

$(GEN_ASM):
	@mkdir -p $(dir $@)
	perl $< linux64 $@

$(LIBCRYPTO_OBJ) $(LIBSSL_OBJ):
	@mkdir -p $(dir $@)
	$(CC) $(OSSL_FLAGS) $(OSSL_CPPFLAGS) $(CPPFLAGS) $(CFLAGS) -Wa,--noexecstack -c $< -o $@

#
# The libraries export the symbols of upstream's version scripts (without
# the versions), like upstream's shared libraries
#
libcrypto3.lib.so: $(LIBCRYPTO_OBJ) libcrypto.map
	$(file >obj/libcrypto.rsp,$(LIBCRYPTO_OBJ))
	$(CC) -shared -Wl,-Bsymbolic -Wl,-soname=$@ -Wl,--version-script=libcrypto.map \
	      @obj/libcrypto.rsp -o $@

libssl3.lib.so: $(LIBSSL_OBJ) libssl.map libcrypto3.lib.so
	$(file >obj/libssl.rsp,$(LIBSSL_OBJ))
	$(CC) -shared -Wl,-Bsymbolic -Wl,-soname=$@ -Wl,--version-script=libssl.map \
	      @obj/libssl.rsp -L. -l:libcrypto3.lib.so -o $@
