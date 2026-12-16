#
# gnss_lto: the GNSS assistance file of the phone's gpsd. Goa
# provides CXX, CPPFLAGS, and CXXFLAGS.
#

OBJ := main.o

all: gnss_lto

%.o: %.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

gnss_lto: $(OBJ)
	$(CXX) $(CXXFLAGS) $^ -o $@

-include $(OBJ:.o=.d)

.PHONY: all
