#
# The VFS pipe plugin of Genode's 'repos/gems' with a fix for Ladybird, see
# plugin.cc. Goa provides CXX (with the link spec of a shared library),
# CPPFLAGS, and CXXFLAGS.
#

all: vfs_pipe.lib.so

plugin.o: plugin.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

vfs_pipe.lib.so: plugin.o
	$(CXX) -shared -Wl,-soname=$@ $< -o $@
