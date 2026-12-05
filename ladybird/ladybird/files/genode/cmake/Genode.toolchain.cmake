#
# Ladybird for Genode: compiled by clang, linked by the Genode tool chain
#
# Expects from the command line (see the Makefile of the project):
#
#   GENODE_CPPFLAGS   include paths and defines of the used APIs, as Goa
#                     provides them, without GCC's own include directory
#   GENODE_LINK_CC    the C compiler of the Genode tool chain with Goa's link
#   GENODE_LINK_CXX   spec, which links the libraries of all used APIs
#   GENODE_LLVM_BIN   directory of clang
#   GENODE_CLANG_RESOURCE_DIR  clang's resource directory (its own headers)
#

set(CMAKE_SYSTEM_NAME      Genode)

# the compiler checks of CMake (try_compile) read this file anew
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES
     GENODE_CPPFLAGS GENODE_INCLUDE_DIRS GENODE_LLVM_BIN GENODE_CLANG_RESOURCE_DIR
     GENODE_LINK_CC GENODE_LINK_CXX)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}")

set(CMAKE_C_COMPILER   ${GENODE_LLVM_BIN}/clang)
set(CMAKE_CXX_COMPILER ${GENODE_LLVM_BIN}/clang++)
set(CMAKE_C_COMPILER_TARGET   aarch64-none-elf)
set(CMAKE_CXX_COMPILER_TARGET aarch64-none-elf)

# Genode's thread-local storage is emulated (__emutls_get_address), as with GCC
set(genode_flags "-Wno-unreachable-code-generic-assoc -femulated-tls -fPIC -ffunction-sections -fdata-sections -D__GENODE__ ${GENODE_CPPFLAGS} -isystem ${GENODE_CLANG_RESOURCE_DIR}/include")

# not the _INIT variables, so that a changed toolchain file takes effect without a new build directory
set(CMAKE_C_FLAGS   "${genode_flags}")
set(CMAKE_CXX_FLAGS "${genode_flags}")

#
# The in-process emulation of UNIX-domain sockets, shared memory, and reserved
# address space (project 'inproc_unix'): its header declares what Genode's libc
# lacks, and each link redirects the libc functions it replaces.
#
foreach (inc_dir IN ITEMS ${GENODE_INCLUDE_DIRS})
	if (EXISTS "${inc_dir}/inproc_unix.wrap")
		file(STRINGS "${inc_dir}/inproc_unix.wrap" inproc_unix_wrap)
		list(JOIN inproc_unix_wrap " " inproc_unix_wrap)
		set(inproc_unix_include "${inc_dir}/inproc_unix.h")
	endif()
endforeach()
if (NOT inproc_unix_include)
	message(FATAL_ERROR "the API 'inproc_unix' is missing")
endif()

string(APPEND CMAKE_C_FLAGS   " -include ${inproc_unix_include}")
string(APPEND CMAKE_CXX_FLAGS " -include ${inproc_unix_include}")
set(CMAKE_EXE_LINKER_FLAGS    "${inproc_unix_wrap}")
set(CMAKE_SHARED_LINKER_FLAGS "${inproc_unix_wrap}")
set(CMAKE_MODULE_LINKER_FLAGS "${inproc_unix_wrap}")

# the compiler checks of CMake compile, linking is up to the rules below
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
