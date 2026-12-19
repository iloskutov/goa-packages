#
# cellid: the import of OpenCellID's cells into the cell database of the
# phone. Goa provides CXX, CPPFLAGS, CXXFLAGS, and LDLIBS.
#

INC := -Iinclude

all: cellid_import

cellid_import: app/cellid_import/main.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP $< -o $@ $(LDLIBS)

-include $(wildcard *.d)

.PHONY: all
