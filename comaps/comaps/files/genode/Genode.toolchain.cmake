#
# CoMaps for Genode: compiled and linked by the Genode tool chain (GCC)
#
# Expects from the command line (see the Makefile of the project):
#
#   GENODE_CC, GENODE_CXX  the compilers of Goa with its link spec (-specs=...)
#   GENODE_CPPFLAGS        include paths and defines of the used APIs
#

set(CMAKE_SYSTEM_NAME      Genode)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}")

# the compiler checks of CMake (try_compile) read this file anew
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES GENODE_CC GENODE_CXX GENODE_CPPFLAGS)

separate_arguments(genode_cc  UNIX_COMMAND "${GENODE_CC}")
separate_arguments(genode_cxx UNIX_COMMAND "${GENODE_CXX}")
list(POP_FRONT genode_cc  CMAKE_C_COMPILER)
list(POP_FRONT genode_cxx CMAKE_CXX_COMPILER)
list(JOIN genode_cc  " " genode_cc_args)
list(JOIN genode_cxx " " genode_cxx_args)

set(genode_flags "-fno-omit-frame-pointer -fPIC -ffunction-sections -fdata-sections -D__GENODE__ ${GENODE_CPPFLAGS}")

# not the _INIT variables, so that a changed toolchain file takes effect
set(CMAKE_C_FLAGS   "${genode_cc_args} ${genode_flags}")
set(CMAKE_CXX_FLAGS "${genode_cxx_args} ${genode_flags}")

# the compiler checks of CMake compile, linking is up to the link spec
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
