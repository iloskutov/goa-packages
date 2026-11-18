#
# The VMM of Genode's os repository (src/server/vmm, arm_v8), built with Goa.
# Goa provides CXX, CPPFLAGS, and CXXFLAGS.

SRC := $(wildcard *.cc) spec/arm_v8/cpu.cc spec/arm_v8/generic_timer.cc
OBJ := $(SRC:.cc=.o)

INC := -I. -Ispec/arm_v8

all: vmm

# the VMM exports 'genode_env' for the back end of libdrm26
vmm: $(OBJ)
	$(CXX) $(CXXFLAGS) $^ -Wl,--export-dynamic -o $@

%.o: %.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

-include $(wildcard *.d spec/arm_v8/*.d)

.PHONY: all
