#
# Test of skia.lib.so. Goa provides CXX, CPPFLAGS (with the Cflags of skia.pc),
# and CXXFLAGS, the link spec links the libraries of the used APIs.
#

all: test-skia

test-skia: main.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++20 -fno-exceptions -fno-rtti main.cc -o $@
