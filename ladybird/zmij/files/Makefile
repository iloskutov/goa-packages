#
# zmij as shared library, like its CMake build. Goa provides CC, CXX,
# CPPFLAGS, CFLAGS, and CXXFLAGS.
#

all: zmij.lib.so

# arm_neon.h of the tool chain as system header (no warnings)
GCC_INC := $(shell $(CC) -print-file-name=include)

zmij.o: zmij/zmij.cc zmij/zmij.h
	$(CXX) -Izmij -isystem $(GCC_INC) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

#
# Ladybird is compiled with uint64_t as 'unsigned long' (Genode's libc headers
# say 'unsigned long long'), so it asks for the templates with that mangling.
#
ALIASES := -Wl,--defsym=_ZN4zmij6detail10to_decimalIdEENS_6dec_fpImEET_=_ZN4zmij6detail10to_decimalIdEENS_6dec_fpIyEET_ \
           -Wl,--defsym=_ZN4zmij6detail10to_decimalIfEENS_6dec_fpImEET_=_ZN4zmij6detail10to_decimalIfEENS_6dec_fpIyEET_

zmij.lib.so: zmij.o
	$(CXX) -shared -Wl,-soname=$@ $(ALIASES) $< -o $@
