#
# LVGL and its Genode glue as one shared library. Goa provides CC, CXX,
# CPPFLAGS, CFLAGS, and CXXFLAGS.
#

# every C file of LVGL, the configuration (lv_conf.h) disables what is unused
LVGL_C := $(shell find lvgl/src -name '*.c')

INC := -I. -Ilvgl/include

OBJS := $(addprefix obj/,$(LVGL_C:.c=.o)) obj/lvgl_genode.o

all: lvgl.lib.so

obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(INC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

obj/%.o: %.cc lvgl_genode.h
	@mkdir -p $(dir $@)
	$(CXX) $(INC) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(OBJS): lv_conf.h

lvgl.lib.so: $(OBJS)
	$(file >obj/lvgl.rsp,$(OBJS))
	$(CXX) -shared -Wl,-soname=$@ @obj/lvgl.rsp -o $@
