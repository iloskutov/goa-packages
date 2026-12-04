#
# Test of HarfBuzz: shaping a string with a TrueType font
#

HB_CFLAGS := $(shell pkg-config --cflags harfbuzz)
HB_LIBS   := $(shell pkg-config --libs harfbuzz)

all: test-harfbuzz

test-harfbuzz: main.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(HB_CFLAGS) main.cc $(HB_LIBS) -o $@
