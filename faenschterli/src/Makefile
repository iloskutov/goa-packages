all: faenschterli faenschterli_keyboard faenschterli_settings

faenschterli: shell.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

faenschterli_keyboard: keyboard.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

faenschterli_settings: settings.cc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@
