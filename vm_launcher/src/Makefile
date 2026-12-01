#
# vm_launcher: runs the VMM and its disks as a VM's description says, on
# Genode's sandbox library. Goa provides CXX, CPPFLAGS, and CXXFLAGS.
#

OBJ := main.o

all: vm_launcher

%.o: %.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

vm_launcher: $(OBJ)
	$(CXX) $(CXXFLAGS) $^ -o $@

-include $(OBJ:.o=.d)

.PHONY: all
