#
# ICU's libraries common (icuuc) and i18n (icui18n) as shared libraries.
# Goa provides CC, CXX, CPPFLAGS, CFLAGS, and CXXFLAGS.
#
# The data is not linked in: ICU opens the file icudt78l.dat (the raw archive)
# in its default data directory /share/icu.
#

UC_SRC   := $(sort $(wildcard icu/common/*.cpp))
I18N_SRC := $(sort $(wildcard icu/i18n/*.cpp))

UC_OBJS   := $(addprefix obj/,$(UC_SRC:.cpp=.o))
I18N_OBJS := $(addprefix obj/,$(I18N_SRC:.cpp=.o))

#
# As ICU's configure on Linux: the exported API is marked by U_EXPORT, the rest
# is hidden. ICU picks the FreeBSD platform (__FreeBSD__), which suits Genode's
# libc: mmap (MAP_SHARED of a ROM file), tzset/tzname for the default time zone.
#
ICU_DEFS := -DU_ATTRIBUTE_DEPRECATED= -D_REENTRANT -DPIC \
            -DU_NO_LINKED_ICUDATA \
            '-DU_ICU_DATA_DEFAULT_DIR="/share/icu"' \
            -fvisibility=hidden

all: icuuc.lib.so icui18n.lib.so

obj/icu/common/%.o: icu/common/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) -Iicu/common $(CPPFLAGS) $(CXXFLAGS) $(ICU_DEFS) \
	       -DU_COMMON_IMPLEMENTATION -c $< -o $@

obj/icu/i18n/%.o: icu/i18n/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) -Iicu/i18n -Iicu/common $(CPPFLAGS) $(CXXFLAGS) $(ICU_DEFS) \
	       -DU_I18N_IMPLEMENTATION -c $< -o $@

icuuc.lib.so: $(UC_OBJS)
	$(file >obj/icuuc.rsp,$(UC_OBJS))
	$(CXX) -shared -Wl,-soname=$@ @obj/icuuc.rsp -o $@

icui18n.lib.so: $(I18N_OBJS) icuuc.lib.so
	$(file >obj/icui18n.rsp,$(I18N_OBJS))
	$(CXX) -shared -Wl,-soname=$@ @obj/icui18n.rsp icuuc.lib.so $(I18N_ALIASES) -o $@

#
# Ladybird is compiled with uint64_t as 'unsigned long' (Genode's libc headers
# say 'unsigned long long'), so it asks for the functions with that mangling.
#
I18N_ALIASES := -Wl,--defsym=_ZN6icu_786number9Precision14incrementExactEms=_ZN6icu_786number9Precision14incrementExactEys
