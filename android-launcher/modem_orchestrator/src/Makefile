#
# modem_orchestrator: Android's init for the modem's daemons, on Genode's
# sandbox library. Goa provides CXX, CPPFLAGS, and CXXFLAGS.
#

OBJ := server/modem_orchestrator/main.o \
       lib/modem_orchestrator/rules.o lib/modem_orchestrator/engine.o

INC := -Iinclude -Iserver/modem_orchestrator

all: modem_orchestrator

%.o: %.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

modem_orchestrator: $(OBJ)
	$(CXX) $(CXXFLAGS) $^ -o $@

-include $(OBJ:.o=.d)

.PHONY: all
