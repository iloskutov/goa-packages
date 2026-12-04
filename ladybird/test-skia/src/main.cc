/*
 * Test of skia.lib.so: draw into a raster surface and print a checksum and
 * a few pixels
 *
 * Shapes, paths, a gradient, a blur, text with a TrueType font of the VFS
 * (/fonts/LiberationSans-Regular.ttf), and a runtime-effect (SkSL) shader.
 *
 * SPDX-License-Identifier: MIT
 */

#include <core/SkBlurTypes.h>
#include <core/SkCanvas.h>
#include <core/SkColorSpace.h>
#include <core/SkData.h>
#include <core/SkFont.h>
#include <core/SkFontMgr.h>
#include <core/SkMaskFilter.h>
#include <core/SkPaint.h>
#include <core/SkPathBuilder.h>
#include <core/SkSurface.h>
#include <core/SkTypeface.h>
#include <effects/SkGradient.h>
#include <effects/SkImageFilters.h>
#include <effects/SkRuntimeEffect.h>
#include <pathops/SkPathOps.h>
#include <ports/SkFontMgr_empty.h>

#include <stdio.h>
#include <stdint.h>
#include <vector>

/* the font of the VFS, another one for a build on the host */
#ifndef FONT_PATH
#define FONT_PATH "/fonts/LiberationSans-Regular.ttf"
#endif

static sk_sp<SkData> read_file(char const *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return nullptr;

	std::vector<char> buf;
	char chunk[4096];
	size_t n;
	while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
		buf.insert(buf.end(), chunk, chunk + n);
	fclose(f);

	return SkData::MakeWithCopy(buf.data(), buf.size());
}


int main()
{
	int const W = 256, H = 256;

	sk_sp<SkSurface> surface =
		SkSurfaces::Raster(SkImageInfo::MakeN32Premul(W, H));
	if (!surface) {
		printf("Error: no raster surface\n");
		return 1;
	}
	SkCanvas &canvas = *surface->getCanvas();

	canvas.clear(SK_ColorWHITE);

	/* rectangle */
	SkPaint paint;
	paint.setColor(SK_ColorRED);
	canvas.drawRect(SkRect::MakeXYWH(10, 10, 100, 60), paint);

	/* anti-aliased path: a triangle minus a circle (path ops) */
	SkPath triangle = SkPathBuilder().moveTo(130, 10).lineTo(246, 10)
	                                 .lineTo(188, 110).close().detach();
	SkPath circle   = SkPath::Circle(188, 45, 20);
	SkPath shape;
	bool const ops_ok = Op(triangle, circle, kDifference_SkPathOp, &shape);
	paint.setAntiAlias(true);
	paint.setColor(SK_ColorBLUE);
	canvas.drawPath(shape, paint);

	/* stroked cubic */
	SkPaint stroke;
	stroke.setAntiAlias(true);
	stroke.setStyle(SkPaint::kStroke_Style);
	stroke.setStrokeWidth(4);
	stroke.setColor(SkColorSetARGB(0xff, 0x00, 0x80, 0x00));
	canvas.drawPath(SkPathBuilder().moveTo(10, 200).cubicTo(60, 120, 120, 280, 246, 200)
	                               .detach(), stroke);

	/* linear gradient */
	SkColor4f const colors[] = { SkColors::kYellow, SkColors::kMagenta };
	SkPoint   const pts[]    = { { 10, 0 }, { 110, 0 } };
	SkPaint gradient;
	gradient.setShader(SkShaders::LinearGradient(pts,
		SkGradient(SkGradient::Colors(colors, SkTileMode::kClamp), {})));
	canvas.drawRect(SkRect::MakeXYWH(10, 80, 100, 40), gradient);

	/* blur: mask filter and image filter */
	SkPaint blur;
	blur.setAntiAlias(true);
	blur.setColor(SK_ColorBLACK);
	blur.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 4.0f));
	canvas.drawCircle(190, 150, 20, blur);

	SkPaint blur2;
	blur2.setColor(SkColorSetARGB(0xff, 0x80, 0x00, 0x80));
	blur2.setImageFilter(SkImageFilters::Blur(3, 3, nullptr));
	canvas.drawRect(SkRect::MakeXYWH(130, 180, 40, 30), blur2);

	/* text with a TrueType font from the VFS */
	sk_sp<SkFontMgr> font_mgr = SkFontMgr_New_Custom_Empty();
	sk_sp<SkData>    data     = read_file(FONT_PATH);
	sk_sp<SkTypeface> typeface = data ? font_mgr->makeFromData(data) : nullptr;
	if (!typeface) {
		printf("Error: could not load the font\n");
		return 1;
	}
	SkString family;
	typeface->getFamilyName(&family);
	printf("font: %zu bytes, family '%s', %d glyphs\n",
	       data->size(), family.c_str(), typeface->countGlyphs());

	SkFont font(typeface, 24);
	font.setEdging(SkFont::Edging::kAntiAlias);
	SkPaint text;
	text.setAntiAlias(true);
	text.setColor(SK_ColorBLACK);
	canvas.drawString("Skia on Genode", 10, 160, font, text);
	printf("text width: %.2f\n", font.measureText("Skia on Genode", 14, SkTextEncoding::kUTF8));

	/* runtime effect (SkSL) */
	auto [effect, error] = SkRuntimeEffect::MakeForShader(SkString(
		"uniform float2 size;"
		"half4 main(float2 p) {"
		"  float2 uv = p / size;"
		"  return half4(half(uv.x), half(uv.y), 0.5, 1);"
		"}"));
	if (!effect) {
		printf("Error: runtime effect: %s\n", error.c_str());
		return 1;
	}
	SkRuntimeShaderBuilder builder(effect);
	builder.uniform("size") = SkV2 { 76, 36 };
	SkPaint rt;
	rt.setShader(builder.makeShader());
	canvas.save();
	canvas.translate(170, 210);
	canvas.drawRect(SkRect::MakeWH(76, 36), rt);
	canvas.restore();

	/* read back and print */
	SkImageInfo const info = SkImageInfo::Make(W, H, kRGBA_8888_SkColorType,
	                                           kPremul_SkAlphaType);
	std::vector<uint32_t> pixels(W*H);
	if (!surface->readPixels(info, pixels.data(), W*4, 0, 0)) {
		printf("Error: readPixels failed\n");
		return 1;
	}

	/* FNV-1a over the RGBA bytes */
	uint64_t hash = 0xcbf29ce484222325ull;
	for (uint32_t p : pixels)
		for (int i = 0; i < 4; i++) {
			hash ^= (p >> (8*i)) & 0xff;
			hash *= 0x100000001b3ull;
		}

	printf("path ops: %s\n", ops_ok ? "ok" : "failed");
	printf("checksum (FNV-1a, RGBA): %016llx\n", (unsigned long long)hash);

	struct { int x, y; char const *what; } const probes[] = {
		{  50,  40, "rect" },          { 188,  45, "hole in path" },
		{ 160,  20, "path" },          {  15, 100, "gradient left" },
		{ 105, 100, "gradient right" }, { 190, 150, "blur center" },
		{ 190, 174, "blur edge" },     { 150, 195, "image-filter blur" },
		{ 171, 211, "sksl top-left" },  { 245, 245, "sksl bottom-right" },
		{   0, 255, "background" },
	};
	for (auto const &p : probes) {
		uint32_t const v = pixels[p.y*W + p.x];
		printf("pixel (%3d,%3d) %-18s RGBA %02x %02x %02x %02x\n", p.x, p.y, p.what,
		       v & 0xff, (v >> 8) & 0xff, (v >> 16) & 0xff, v >> 24);
	}

	/* coverage of the text: dark pixels in its box */
	unsigned dark = 0;
	for (int y = 135; y < 166; y++)
		for (int x = 10; x < 180; x++)
			if ((pixels[y*W + x] & 0xff) < 0x80) dark++;
	printf("text: %u dark pixels\n", dark);

	printf("test-skia done\n");
	return 0;
}
