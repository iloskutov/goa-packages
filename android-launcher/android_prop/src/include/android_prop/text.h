/*
 * \brief  getprop text ("[name]: [value]" lines), build.prop, bootconfig
 *         and the persist file
 * \author Ivan Loskutov
 * \date   2026-09-26
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__ANDROID_PROP__TEXT_H_
#define _INCLUDE__ANDROID_PROP__TEXT_H_

#include <android_prop/table.h>
#include <string.h>

namespace Android_prop {

	inline bool is_persist(char const *name) { return !strncmp(name, "persist.", 8); }

	/**
	 * Call 'fn(name, value)' for every "[name]: [value]" line
	 *
	 * Other lines are skipped. 'fn' returns true to count the entry.
	 *
	 * \return number of counted entries
	 */
	template <typename FN>
	unsigned parse_getprop(char const *text, size_t len, FN const &fn)
	{
		unsigned n = 0;
		size_t   i = 0;
		while (i < len) {
			size_t e = i;
			while (e < len && text[e] != '\n') e++;

			char line[NAME_MAX_LEN + LONG_VALUE_MAX + 8];
			size_t const l = e - i < sizeof(line) - 1 ? e - i : sizeof(line) - 1;
			memcpy(line, text + i, l);
			line[l] = 0;
			i = e + 1;

			char *name       = strchr(line, '[');
			char *name_end   = name ? strchr(name, ']') : nullptr;
			char *value      = name_end ? strchr(name_end, '[') : nullptr;
			char *value_end  = value ? strrchr(value, ']') : nullptr;
			if (!value_end) continue;
			*name_end = 0;
			*value_end = 0;
			if (fn((char const *)name + 1, (char const *)value + 1)) n++;
		}
		return n;
	}

	/**
	 * Call 'fn(name, value)' for every "name=value" line of a build.prop
	 *
	 * As Android's init reads them (LoadProperties): name and value
	 * trimmed, '#' comments, empty lines and 'import' lines skipped.
	 *
	 * \return number of counted entries
	 */
	template <typename FN>
	unsigned parse_build_prop(char const *text, size_t len, FN const &fn)
	{
		auto space = [] (char c) { return c == ' ' || c == '\t' || c == '\r'; };

		unsigned n = 0;
		size_t   i = 0;
		while (i < len) {
			size_t e = i;
			while (e < len && text[e] != '\n' && text[e] != 0) e++;
			if (e < len && text[e] == 0) len = e;

			char line[NAME_MAX_LEN + LONG_VALUE_MAX + 8];
			size_t const l = e - i < sizeof(line) - 1 ? e - i : sizeof(line) - 1;
			memcpy(line, text + i, l);
			line[l] = 0;
			i = e + 1;

			char *s = line;
			while (space(*s)) s++;
			if (!*s || *s == '#' || !strncmp(s, "import ", 7))
				continue;

			char *eq = strchr(s, '=');
			if (!eq) continue;

			char *name_end = eq;
			while (name_end > s && space(name_end[-1])) name_end--;
			*name_end = 0;

			char *value = eq + 1;
			while (space(*value)) value++;
			char *value_end = value + strlen(value);
			while (value_end > value && space(value_end[-1])) value_end--;
			*value_end = 0;

			if (*s && fn((char const *)s, (char const *)value)) n++;
		}
		return n;
	}

	/**
	 * Call 'fn(name, value)' for the 'androidboot.*' options of a bootconfig
	 *
	 * As Android's init does (ProcessBootconfig, ExportKernelBootProps):
	 * 'androidboot.<x> = <value>' (the value maybe quoted) becomes
	 * 'ro.boot.<x>'; 'androidboot.<x> := <value>', the override of the
	 * bootconfig syntax (most of the Pixel boot loader's entries), the
	 * same, its value replacing an earlier one as any later value does.
	 * ro.boot.serialno, mode, baseband, bootloader, hardware and revision
	 * also become ro.serialno, ro.bootmode, ro.baseband, ro.bootloader,
	 * ro.hardware and ro.revision, with init's default if the bootconfig
	 * has none or an empty one ("unknown", "0" for the revision, none for
	 * the serial number; the Pixel boot loader gives no mode, which rild
	 * needs as "unknown" to power the radio on). The text ends at a null.
	 *
	 * \return number of counted entries
	 */
	template <typename FN>
	unsigned parse_bootconfig(char const *text, size_t len, FN const &fn)
	{
		struct Exported { char const *src, *dst, *fallback; };
		static Exported const exported[] = {
			{ "serialno",   "ro.serialno",   ""        },
			{ "mode",       "ro.bootmode",   "unknown" },
			{ "baseband",   "ro.baseband",   "unknown" },
			{ "bootloader", "ro.bootloader", "unknown" },
			{ "hardware",   "ro.hardware",   "unknown" },
			{ "revision",   "ro.revision",   "0"       } };

		enum { NUM_EXPORTED = sizeof(exported) / sizeof(exported[0]) };
		static char values[NUM_EXPORTED][LONG_VALUE_MAX];  /* not on the stack */
		bool given[NUM_EXPORTED] { };

		static char const prefix[] = "androidboot.";
		size_t const plen = sizeof(prefix) - 1;

		unsigned const n = parse_build_prop(text, len, [&] (char const *full, char const *value) {

			/* the name without the ':' of ':=' */
			char name[NAME_MAX_LEN];
			size_t nl = strlen(full);
			if (nl && full[nl - 1] == ':') nl--;
			while (nl && (full[nl - 1] == ' ' || full[nl - 1] == '\t')) nl--;
			if (nl >= sizeof(name)) return false;
			memcpy(name, full, nl);
			name[nl] = 0;

			if (strncmp(name, prefix, plen) || !name[plen])
				return false;

			/* a quoted value */
			char v[LONG_VALUE_MAX];
			size_t vl = strlen(value);
			if (vl >= 2 && value[0] == '"' && value[vl - 1] == '"') { value++; vl -= 2; }
			if (vl >= sizeof(v)) vl = sizeof(v) - 1;
			memcpy(v, value, vl);
			v[vl] = 0;

			char boot[NAME_MAX_LEN];
			size_t const bl = strlen(name + plen);
			if (8 + bl >= sizeof(boot)) return false;
			memcpy(boot, "ro.boot.", 8);
			memcpy(boot + 8, name + plen, bl + 1);

			for (unsigned i = 0; i < NUM_EXPORTED; i++)
				if (!strcmp(name + plen, exported[i].src)) {
					memcpy(values[i], v, vl + 1);
					given[i] = true;
				}
			return fn((char const *)boot, (char const *)v);
		});

		/* ExportKernelBootProps, after all entries */
		for (unsigned i = 0; i < NUM_EXPORTED; i++) {
			char const *v = (given[i] && values[i][0]) ? values[i] : exported[i].fallback;
			if (*v) fn(exported[i].dst, v);
		}
		return n;
	}

	/**
	 * Write the persist.* properties of 'table' to 'path'
	 *
	 * Writes '<path>.tmp' and renames it over 'path'.
	 *
	 * \return false on any file error (the previous file stays in place)
	 */
	bool write_persist_file(Table const &, char const *path);
}

#endif /* _INCLUDE__ANDROID_PROP__TEXT_H_ */
