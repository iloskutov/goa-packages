#
# gnss_nmea: the GNSS state from the NMEA output of the phone's gpsd. Goa
# provides CXX, CPPFLAGS, and CXXFLAGS.
#

OBJ := main.o

all: gnss_nmea

%.o: %.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

gnss_nmea: $(OBJ)
	$(CXX) $(CXXFLAGS) $^ -o $@

-include $(OBJ:.o=.d)

.PHONY: all
