#
# location_replay: a recorded track as the channel 'location'. Goa provides
# CXX, CPPFLAGS, CXXFLAGS, and LDLIBS.
#

all: location_replay

location_replay: app/location_replay/main.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP $< -o $@ $(LDLIBS)

-include $(wildcard *.d)

.PHONY: all
