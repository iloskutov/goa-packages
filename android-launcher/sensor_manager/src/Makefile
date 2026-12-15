#
# sensor_manager: Android's sensor manager interface for the phone's
# daemons. Goa provides CXX, CPPFLAGS, and CXXFLAGS.
#

OBJ := main.o

all: sensor_manager

%.o: %.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

sensor_manager: $(OBJ)
	$(CXX) $(CXXFLAGS) $^ -o $@

-include $(OBJ:.o=.d)

.PHONY: all
