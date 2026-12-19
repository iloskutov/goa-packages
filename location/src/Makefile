#
# location: the fused position (location) and its source from the cells
# (cell_location). Goa provides CXX, CPPFLAGS, CXXFLAGS, and LDLIBS.
#

INC := -Iinclude

APPS := location cell_location

all: $(APPS)

$(APPS): %: app/%/main.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP $< -o $@ $(LDLIBS)

-include $(wildcard *.d)

.PHONY: all
