#
# Library of the Android system properties, used by the property server and
# by the Android loader, and the property server. Goa provides CXX,
# CPPFLAGS, and CXXFLAGS.
#

LIB_SRC := table.cc queue.cc policy.cc persist.cc

INC := -Iinclude

all: android_prop.lib.so android_prop

lib/android_prop/%.o: lib/android_prop/%.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -fPIC -c $< -o $@

android_prop.lib.so: $(addprefix lib/android_prop/,$(LIB_SRC:.cc=.o))
	$(CXX) -shared -Wl,-soname=$@ $^ -o $@

android_prop: server/android_prop/main.cc android_prop.lib.so
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -MF android_prop.d -MT $@ $< -L. -l:android_prop.lib.so -o $@

-include $(addprefix lib/android_prop/,$(LIB_SRC:.cc=.d)) android_prop.d

.PHONY: all
