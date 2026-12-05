#
# The dependencies of Ladybird on Genode, in place of check_for_dependencies
#
# Goa links the libraries of all used APIs to every binary (its link spec), and
# its CPPFLAGS hold their include paths, so the targets of the libraries carry
# nothing but are there for Ladybird's CMake files to name.
#

include_guard()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Git REQUIRED)
find_package(PkgConfig REQUIRED)

macro(genode_interface_target name)
	if (NOT TARGET ${name})
		add_library(${name} INTERFACE IMPORTED GLOBAL)
	endif()
endmacro()

foreach (target IN ITEMS
         mimalloc FastFloat::fast_float simdutf::simdutf zmij::zmij harfbuzz
         JPEG::JPEG WebP::webp WebP::webpdemux WebP::libwebpmux WebP::webpdecoder
         CURL::libcurl ICU::data ICU::i18n ICU::uc OpenSSL::Crypto OpenSSL::SSL
         SDL3::SDL3 simdjson::simdjson SQLite::SQLite3 SQLite3::SQLite3
         Threads::Threads ZLIB::ZLIB
         PkgConfig::LIBPSL PkgConfig::LIBEDIT PkgConfig::AVCODEC PkgConfig::AVUTIL
         PkgConfig::LIBSWRESAMPLE PkgConfig::skia LIBAVIF::LIBAVIF avif)
	genode_interface_target(${target})
endforeach()

set(Threads_FOUND TRUE)
set(CMAKE_THREAD_LIBS_INIT "")
set(CMAKE_USE_PTHREADS_INIT TRUE)

set(LIBEDIT_FOUND OFF)
set(PDFJS_FOUND OFF)
set(cpptrace_FOUND OFF)
set(Backtrace_FOUND OFF)
set(HAS_FONTCONFIG OFF CACHE BOOL "" FORCE)
set(HAS_VULKAN OFF CACHE BOOL "" FORCE)
set(USE_VULKAN_DMABUF_IMAGES OFF CACHE BOOL "" FORCE)
set(HAS_DIRECTX OFF CACHE BOOL "" FORCE)
set(ANGLE_TARGETS "")
set(SKIA_TARGET PkgConfig::skia)
add_library(skia ALIAS PkgConfig::skia)

# header-only libraries, found in the include paths of their APIs
foreach (inc_dir IN ITEMS ${GENODE_INCLUDE_DIRS})
	if (EXISTS "${inc_dir}/llvm-libc/shared/math.h")
		set(LLVM_LIBC_INCLUDE_DIR "${inc_dir}" CACHE PATH "" FORCE)
	endif()
	if (EXISTS "${inc_dir}/wuffs/wuffs-v0.3.c")
		set(WUFFS_INCLUDE_DIR "${inc_dir}" CACHE PATH "" FORCE)
	endif()
endforeach()

# FFmpeg's headers for code that calls it through the functions LibMediaCodecs loads
function(ladybird_use_bundled_ffmpeg_headers target)
endfunction()
