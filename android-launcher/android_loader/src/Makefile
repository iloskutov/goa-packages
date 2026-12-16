#
# The Android loader runs unmodified bionic programs of the phone: the ELF
# linker 'android_elf' maps a program and its libraries, the runtime
# 'android_rt' provides what they import from bionic's libc, libm, libdl,
# and liblog, natively on Genode. A profile library holds what is specific
# to one program. Goa provides CXX, CPPFLAGS, and CXXFLAGS.
#

ELF_SRC := object.cc linker.cc

RT_SRC  := runtime.cc io.cc fifo.cc sym_stdio.cc sym_log.cc sym_string.cc sym_thread.cc \
           sym_file.cc sym_prop.cc sym_dl.cc sym_locale.cc sym_system.cc \
           sym_fortify.cc dev.cc chardev.cc sym_parcel.cc sym_binder.cc \
           sym_signal.cc sym_platform.cc sym_unwind.cc sock.cc profile.cc \
           prop_service.cc sym_ril.cc sym_math.cc

OBJ := app/android_loader/main.o \
       $(addprefix lib/android_elf/,$(ELF_SRC:.cc=.o)) \
       $(addprefix lib/android_rt/,$(RT_SRC:.cc=.o)) \
       lib/android_rt/entry.o lib/android_rt/unwind.o

#
# The unwinder of the Android objects, which bionic's libc contains: the
# tool chain's libgcc_eh linked into one object, with the functions the
# objects import renamed to android_unwind_*, everything else local, and its
# dl_iterate_phdr renamed to the walk over the objects of sym_unwind.cc. The
# loader's own code keeps the unwinder of ld.lib.so.
#
UNWIND_FN := RaiseException Resume DeleteException GetIP GetIPInfo \
             GetLanguageSpecificData GetRegionStart SetGR SetIP \
             GetDataRelBase GetTextRelBase

LIBGCC_EH := $(shell $(CC) -print-file-name=libgcc_eh.a)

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

lib/android_rt/unwind.o: $(LIBGCC_EH)
	$(CROSS_DEV_PREFIX)ld -r $(addprefix -u _Unwind_,$(UNWIND_FN)) $< -o $@.tmp
	$(CROSS_DEV_PREFIX)objcopy \
		$(foreach f,$(UNWIND_FN),--redefine-sym _Unwind_$f=android_unwind_$f) \
		--redefine-sym dl_iterate_phdr=art_unwind_iterate_phdr \
		$(addprefix --keep-global-symbol=android_unwind_,$(UNWIND_FN)) \
		$@.tmp $@
	rm $@.tmp

lib/android_profile_cbd/profile_cbd.o: lib/android_profile_cbd/profile_cbd.cc
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -fPIC -MMD -MP -c $< -o $@

android_profile_cbd.lib.so: lib/android_profile_cbd/profile_cbd.o
	$(CXX) -shared -Wl,-soname=$@ $^ -o $@

# headers each object depends on, written by the compiler
-include $(OBJ:.o=.d) lib/android_profile_cbd/profile_cbd.d

.PHONY: all
