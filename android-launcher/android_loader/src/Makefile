#
# The Android loader runs unmodified bionic programs of the phone: the ELF
# linker 'android_elf' maps a program and its libraries, the runtime
# 'android_rt' provides what they import from bionic's libc, libm, libdl,
# and liblog, natively on Genode. A profile library holds what is specific
# to one program. Goa provides CXX, CPPFLAGS, and CXXFLAGS.
#

ELF_SRC := object.cc linker.cc

RT_SRC  := runtime.cc io.cc sym_stdio.cc sym_log.cc sym_string.cc sym_thread.cc \
           sym_file.cc sym_prop.cc sym_dl.cc sym_locale.cc sym_system.cc \
           sym_fortify.cc dev.cc chardev.cc sym_parcel.cc sym_binder.cc \
           sym_signal.cc sym_platform.cc sock.cc profile.cc prop_service.cc

OBJ := app/android_loader/main.o \
       $(addprefix lib/android_elf/,$(ELF_SRC:.cc=.o)) \
       $(addprefix lib/android_rt/,$(RT_SRC:.cc=.o)) \
       lib/android_rt/entry.o

INC := -Iinclude -Ilib/android_elf/include -Ilib/android_rt/include

CC_OPT_lib/android_rt/sym_locale   := -Wno-builtin-declaration-mismatch
CC_OPT_lib/android_rt/sym_platform := -Wno-format-truncation

all: android_loader android_profile_cbd.lib.so

%.o: %.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) $(CC_OPT_$*) -MMD -MP -c $< -o $@

%.o: %.S
	$(CC) $(CPPFLAGS) -c $< -o $@

android_loader: $(OBJ)
	$(CXX) $(CXXFLAGS) $^ -o $@

lib/android_profile_cbd/profile_cbd.o: lib/android_profile_cbd/profile_cbd.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -fPIC -MMD -MP -c $< -o $@

android_profile_cbd.lib.so: lib/android_profile_cbd/profile_cbd.o
	$(CXX) -shared -Wl,-soname=$@ $^ -o $@

# headers each object depends on, written by the compiler
-include $(OBJ:.o=.d) lib/android_profile_cbd/profile_cbd.d

.PHONY: all
