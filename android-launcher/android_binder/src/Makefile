#
# Native binder primitives shared by the Android loader and native Genode
# clients: parcel format with the AParcel_*/AStatus_* API, callback ring,
# client connection to an Android_binder service. Goa provides CXX,
# CPPFLAGS, and CXXFLAGS.
#

LIB_SRC := parcel.cc client_core.cc client.cc

INC := -Iinclude

all: android_binder.lib.so

lib/android_binder/%.o: lib/android_binder/%.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -fPIC -c $< -o $@

android_binder.lib.so: $(addprefix lib/android_binder/,$(LIB_SRC:.cc=.o))
	$(CXX) -shared -Wl,-soname=$@ $^ -o $@

.PHONY: all
