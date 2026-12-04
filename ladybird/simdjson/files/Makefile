#
# simdjson as shared library from the amalgamation of the release. On arm64,
# it has only the NEON implementation (arm64), which is always available. Goa provides CC,
# CXX, CPPFLAGS, CFLAGS, and CXXFLAGS.
#

# arm_neon.h of the tool chain as system header (no warnings)
GCC_INC := $(shell $(CC) -print-file-name=include)

all: simdjson.lib.so

simdjson.o: simdjson/singleheader/simdjson.cpp simdjson/singleheader/simdjson.h
	$(CXX) -Isimdjson/singleheader -isystem $(GCC_INC) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

simdjson.lib.so: simdjson.o
	$(CXX) -shared -Wl,-soname=$@ $< -o $@
