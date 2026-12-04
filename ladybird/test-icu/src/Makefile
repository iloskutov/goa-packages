#
# Test of ICU: data loading, break iteration, number formatting, collation,
# time zones, date formatting, normalization
#

ICU_CFLAGS := $(shell pkg-config --cflags icu-i18n icu-uc)
ICU_LIBS   := $(shell pkg-config --libs icu-i18n icu-uc)

all: test-icu

test-icu: main.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(ICU_CFLAGS) main.cc $(ICU_LIBS) -o $@
