#
# rild_modem: Genode's modem interface served by the phone's rild. Goa
# provides CXX, CPPFLAGS, and CXXFLAGS.
#

OBJ := app/rild_modem/main.o lib/rild_modem/logic.o lib/sms_pdu/sms_pdu.o

INC := -Iinclude

all: rild_modem

%.o: %.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

rild_modem: $(OBJ)
	$(CXX) $(CXXFLAGS) $^ -o $@

-include $(OBJ:.o=.d)

.PHONY: all
