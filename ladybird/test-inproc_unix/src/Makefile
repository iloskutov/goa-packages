WRAP_FILE := $(firstword $(foreach d,$(subst -I,,$(filter -I%,$(CPPFLAGS))),$(wildcard $(d)/inproc_unix.wrap)))

all: test-inproc_unix

test-inproc_unix: main.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(shell cat $(WRAP_FILE)) $< -o $@
