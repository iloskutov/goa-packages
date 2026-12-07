#
# telephony: modem_link, call_log_store, sms_store, notifications,
# contacts_service, modem_stub. Goa provides CXX, CPPFLAGS, and CXXFLAGS.
#

INC := -Iinclude

APPS := modem_link sms_store notifications modem_stub

all: $(APPS) call_log_store contacts_service

$(APPS): %: app/%/main.cc
	$(CXX) $(INC) -Iapp/$* $(CPPFLAGS) $(CXXFLAGS) -MMD -MP $< -o $@

call_log_store: app/call_log/main.cc
	$(CXX) $(INC) -Iapp/call_log $(CPPFLAGS) $(CXXFLAGS) -MMD -MP $< -o $@

contacts_service: server/contacts/main.cc
	$(CXX) $(INC) -Iserver/contacts $(CPPFLAGS) $(CXXFLAGS) -MMD -MP $< -o $@

-include $(wildcard *.d)

.PHONY: all
