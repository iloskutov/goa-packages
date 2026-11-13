#
# telephony: modem_link, call_log, sms_store, notifications,
# contacts_service, modem_stub. Goa provides CXX, CPPFLAGS, and CXXFLAGS.
#

INC := -Iinclude

APPS := modem_link call_log sms_store notifications modem_stub

all: $(APPS) contacts_service

$(APPS): %: app/%/main.cc
	$(CXX) $(INC) -Iapp/$* $(CPPFLAGS) $(CXXFLAGS) -MMD -MP $< -o $@

contacts_service: server/contacts/main.cc
	$(CXX) $(INC) -Iserver/contacts $(CPPFLAGS) $(CXXFLAGS) -MMD -MP $< -o $@

-include $(wildcard *.d)

.PHONY: all
