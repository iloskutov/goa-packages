/*
 * Configuration of libpsl for Genode: the built-in list, no IDNA library
 * for run-time conversions (psl_str_to_utf8lower and the UTF-8 input of the
 * lookups are unsupported, the lookups take ASCII/punycode domains)
 */

#define PACKAGE_VERSION "0.23.3"
#define ENABLE_BUILTIN 1
#define HAVE_VISIBILITY 1
#define HAVE_UNISTD_H 1
#define HAVE_STDINT_H 1
#define HAVE_DIRENT_H 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_FMEMOPEN 1
#define HAVE_NL_LANGINFO 1
