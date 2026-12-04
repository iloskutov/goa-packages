/*
 * \brief  Test of HarfBuzz on Genode
 * \date   2026-11-29
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>

#include <hb.h>
#include <hb-ot.h>

static char const *font_path = "/fonts/LiberationSans-Regular.ttf";

static void shape(hb_font_t *font, char const *text, char const *features)
{
	hb_buffer_t *buffer = hb_buffer_create();
	hb_buffer_add_utf8(buffer, text, -1, 0, -1);
	hb_buffer_guess_segment_properties(buffer);

	hb_feature_t feature[4];
	unsigned     num_features = 0;
	if (features && hb_feature_from_string(features, -1, &feature[0]))
		num_features = 1;

	hb_shape(font, buffer, feature, num_features);

	unsigned length = 0;
	hb_glyph_info_t     const *info = hb_buffer_get_glyph_infos(buffer, &length);
	hb_glyph_position_t const *pos  = hb_buffer_get_glyph_positions(buffer, &length);

	printf("shape \"%s\"%s%s (%s): %u glyphs\n", text,
	       features ? " with " : "", features ? features : "",
	       hb_direction_to_string(hb_buffer_get_direction(buffer)), length);

	char line[1024] = { };
	hb_position_t total = 0;
	for (unsigned i = 0; i < length; i++) {
		char glyph[64];
		snprintf(glyph, sizeof(glyph), " %u:%d", info[i].codepoint, pos[i].x_advance);
		strncat(line, glyph, sizeof(line) - strlen(line) - 1);
		total += pos[i].x_advance;
	}
	printf("  gid:advance%s\n  total advance %d\n", line, total);

	hb_buffer_destroy(buffer);
}

int main()
{
	setvbuf(stdout, nullptr, _IOLBF, 0);

	printf("HarfBuzz version %s\n", hb_version_string());

	hb_blob_t *blob = hb_blob_create_from_file_or_fail(font_path);
	if (!blob) {
		printf("could not read %s\n", font_path);
		return 1;
	}
	printf("font file %s: %u bytes\n", font_path, hb_blob_get_length(blob));

	hb_face_t *face = hb_face_create(blob, 0);
	hb_font_t *font = hb_font_create(face);

	char family[64]; unsigned family_len = sizeof(family);
	hb_ot_name_get_utf8(face, HB_OT_NAME_ID_FONT_FAMILY, hb_language_from_string("en", -1),
	                    &family_len, family);
	printf("face: family \"%s\", %u glyphs, upem %u\n", family,
	       hb_face_get_glyph_count(face), hb_face_get_upem(face));

	hb_position_t ascender = 0, descender = 0;
	hb_ot_metrics_get_position(font, HB_OT_METRICS_TAG_HORIZONTAL_ASCENDER,  &ascender);
	hb_ot_metrics_get_position(font, HB_OT_METRICS_TAG_HORIZONTAL_DESCENDER, &descender);
	printf("metrics: ascender %d, descender %d\n", ascender, descender);

	shape(font, "Hello, Genode!", nullptr);
	shape(font, "AVATAR office", nullptr);
	shape(font, "AVATAR office", "-kern");
	shape(font, "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d", nullptr);  /* Hebrew "shalom" */

	hb_codepoint_t gid = 0;
	hb_glyph_extents_t extents { };
	if (hb_font_get_nominal_glyph(font, 'g', &gid) && hb_font_get_glyph_extents(font, gid, &extents))
		printf("glyph 'g': gid %u, extents x %d y %d w %d h %d\n", gid,
		       extents.x_bearing, extents.y_bearing, extents.width, extents.height);

	hb_font_destroy(font);
	hb_face_destroy(face);
	hb_blob_destroy(blob);

	printf("test-harfbuzz succeeded\n");
	return 0;
}
