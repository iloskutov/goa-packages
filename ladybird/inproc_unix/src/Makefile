#
# The library, from the files of the project's 'src' and 'include'
#

OBJS := inproc_unix.o reservation.o compat.o

all: inproc_unix.lib.so

%.o: %.cc include/inproc_unix.h internal.h
	$(CXX) -Iinclude $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

inproc_unix.lib.so: $(OBJS) include/inproc_unix.wrap
	$(CXX) -shared -Wl,-soname=$@ $(shell cat include/inproc_unix.wrap) $(OBJS) -o $@
