#
# Broker of the fifos between Android processes. Goa provides CXX,
# CPPFLAGS, and CXXFLAGS.
#

INC := -Iinclude

all: android_fifo

android_fifo: server/android_fifo/main.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -MF android_fifo.d -MT $@ $< -o $@

-include android_fifo.d

.PHONY: all
