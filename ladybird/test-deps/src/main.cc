/*
 * Test of the smaller dependencies of Ladybird: each library a bit, with the
 * headers included like Ladybird includes them
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>

#include <simdutf.h>
#include <simdjson.h>
#include <zmij.h>
#include <zmij-to-chars.h>
#include <fast_float/fast_float.h>
#include <sqlite3.h>
#include <jpeglib.h>
#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/mux.h>
#include <sharpyuv/sharpyuv.h>

#define LIBC_MATH (LIBC_MATH_NO_ERRNO | LIBC_MATH_NO_EXCEPT | LIBC_MATH_ASSUME_ROUND_NEAREST_ONLY)
#define LIBC_NAMESPACE __llvm_libc_test
#include <shared/math.h>

#define WUFFS_IMPLEMENTATION
#define WUFFS_CONFIG__STATIC_FUNCTIONS
#define WUFFS_CONFIG__MODULES
#define WUFFS_CONFIG__MODULE__BASE__CORE
#define WUFFS_CONFIG__MODULE__BASE__INTERFACES
#define WUFFS_CONFIG__MODULE__BASE__PIXCONV
#define WUFFS_CONFIG__MODULE__GIF
#define WUFFS_CONFIG__MODULE__LZW
#include <wuffs/wuffs-v0.3.c>

#include "test_data.h"

static int failed = 0;

static void check(char const *what, bool ok)
{
	printf("%s: %s\n", what, ok ? "ok" : "FAILED");
	if (!ok) failed++;
}


static void test_simdutf()
{
	char const utf8[] = "Gr\xc3\xbc\xc3\x9f" "e \xe2\x82\xac \xf0\x9f\x98\x80";
	size_t const len  = strlen(utf8);

	std::string const impl { simdutf::get_active_implementation()->name() };
	printf("simdutf %s, active implementation: %s\n", SIMDUTF_VERSION, impl.c_str());

	check("simdutf validate_utf8", simdutf::validate_utf8(utf8, len));
	check("simdutf reject invalid UTF-8", !simdutf::validate_utf8("\xc3\x28", 2));

	size_t const utf16_len = simdutf::utf16_length_from_utf8(utf8, len);
	char16_t utf16[32];
	size_t const n16 = simdutf::convert_utf8_to_utf16le(utf8, len, utf16);
	check("simdutf UTF-8 -> UTF-16", n16 == utf16_len && n16 == 10 && utf16[2] == 0xfc
	                                 && utf16[8] == 0xd83d && utf16[9] == 0xde00);

	auto const r = simdutf::utf8_length_from_utf16_with_replacement(utf16, n16);
	char back[32];
	size_t const n8 = simdutf::convert_utf16le_to_utf8(utf16, n16, back);
	check("simdutf UTF-16 -> UTF-8", n8 == len && r.count == len && memcmp(back, utf8, len) == 0);
}


static void test_simdjson()
{
	simdjson::padded_string json(std::string(
		"{\"name\":\"Ladybird\",\"numbers\":[1,2.5,-3e2],\"ok\":true}"));

	simdjson::dom::parser parser;
	simdjson::dom::element doc;
	auto error = parser.parse(json).get(doc);

	printf("simdjson %s, active implementation: %s\n", SIMDJSON_VERSION,
	       simdjson::get_active_implementation()->name().c_str());

	std::string_view name;
	double sum = 0;
	bool ok = !error && !doc["name"].get(name);
	simdjson::dom::array numbers;
	if (ok) ok = !doc["numbers"].get(numbers);
	if (ok)
		for (auto n : numbers) {
			double d = 0;
			if (n.get(d)) ok = false;
			sum += d;
		}
	check("simdjson dom parse", ok && name == "Ladybird" && sum == -296.5);

	simdjson::ondemand::parser od_parser;
	simdjson::ondemand::document od_doc;
	bool od_ok = !od_parser.iterate(json).get(od_doc);
	bool flag = false;
	if (od_ok) od_ok = !od_doc["ok"].get(flag);
	check("simdjson ondemand parse", od_ok && flag);
}


static void test_zmij()
{
	char buf[zmij::buffer_sizes<double>::shortest + 1];
	char *end = zmij::write(buf, sizeof(buf) - 1, 0.1);
	*end = 0;
	printf("zmij 0.1 -> %s\n", buf);
	bool ok = strcmp(buf, "0.1") == 0;

	end = zmij::write(buf, sizeof(buf) - 1, 6.02214076e23);
	*end = 0;
	printf("zmij 6.02214076e23 -> %s\n", buf);
	ok = ok && strcmp(buf, "6.02214076e+23") == 0;

	char fixed[zmij::buffer_sizes<double>::fixed];
	auto r = zmij::to_chars(fixed, fixed + sizeof(fixed), 3.14159, zmij::chars_format::fixed, 2);
	*r.ptr = 0;
	printf("zmij to_chars(3.14159, fixed, 2) -> %s\n", fixed);
	check("zmij", ok && strcmp(fixed, "3.14") == 0);
}


static void test_fast_float()
{
	char const in[] = "3.1415926535897932 rest";
	double d = 0;
	auto r = fast_float::from_chars(in, in + strlen(in), d);
	printf("fast_float \"%s\" -> %.17g\n", in, d);
	check("fast_float", r.ec == std::errc() && d == 3.1415926535897932 && *r.ptr == ' ');
}


static void test_llvm_libc()
{
	double const s = LIBC_NAMESPACE::shared::sin(0.5);
	float  const c = LIBC_NAMESPACE::shared::cosf(0.0f);
	printf("llvm-libc sin(0.5) = %.17g, cosf(0) = %g\n", s, (double)c);
	check("llvm-libc", s == 0.479425538604203 && c == 1.0f);
}


static void test_sqlite()
{
	printf("sqlite %s, threadsafe %d\n", sqlite3_libversion(), sqlite3_threadsafe());

	sqlite3 *db = nullptr;
	bool ok = sqlite3_open(":memory:", &db) == SQLITE_OK;
	ok = ok && sqlite3_exec(db,
		"CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT, value REAL);"
		"INSERT INTO t (name, value) VALUES ('one', 1.5), ('two', 2.5), ('three', 3.0);",
		nullptr, nullptr, nullptr) == SQLITE_OK;

	sqlite3_stmt *stmt = nullptr;
	ok = ok && sqlite3_prepare_v2(db,
		"SELECT name, value FROM t WHERE value > ? ORDER BY id", -1, &stmt, nullptr) == SQLITE_OK;
	ok = ok && sqlite3_bind_double(stmt, 1, 2.0) == SQLITE_OK;

	int rows = 0;
	double sum = 0;
	while (ok && sqlite3_step(stmt) == SQLITE_ROW) {
		printf("sqlite row: %s %g\n", sqlite3_column_text(stmt, 0), sqlite3_column_double(stmt, 1));
		sum += sqlite3_column_double(stmt, 1);
		rows++;
	}
	sqlite3_finalize(stmt);

	/* like Ladybird's LibDatabase: WAL is requested, the applied mode is read back */
	char const *mode = "";
	ok = ok && sqlite3_prepare_v2(db, "PRAGMA journal_mode=WAL;", -1, &stmt, nullptr) == SQLITE_OK;
	if (ok && sqlite3_step(stmt) == SQLITE_ROW)
		mode = (char const *)sqlite3_column_text(stmt, 0);
	printf("sqlite journal mode after 'PRAGMA journal_mode=WAL': %s\n", mode);
	sqlite3_finalize(stmt);
	sqlite3_close(db);

	check("sqlite3", ok && rows == 2 && sum == 5.5);

	/* a database file (in a RAM file system), with a transaction */
	ok = sqlite3_open("/tmp/test.db", &db) == SQLITE_OK;
	mode = "";
	ok = ok && sqlite3_prepare_v2(db, "PRAGMA journal_mode=WAL;", -1, &stmt, nullptr) == SQLITE_OK;
	if (ok && sqlite3_step(stmt) == SQLITE_ROW)
		printf("sqlite file journal mode after 'PRAGMA journal_mode=WAL': %s\n",
		       sqlite3_column_text(stmt, 0));
	sqlite3_finalize(stmt);
	ok = ok && sqlite3_exec(db,
		"BEGIN IMMEDIATE;"
		"CREATE TABLE f (k TEXT UNIQUE, v BLOB);"
		"INSERT INTO f VALUES ('a', x'0102'), ('b', zeroblob(100000));"
		"COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK;
	sqlite3_close(db);

	long long total = 0;
	ok = ok && sqlite3_open("/tmp/test.db", &db) == SQLITE_OK;
	ok = ok && sqlite3_prepare_v2(db, "SELECT sum(length(v)) FROM f", -1, &stmt, nullptr) == SQLITE_OK;
	if (ok && sqlite3_step(stmt) == SQLITE_ROW)
		total = sqlite3_column_int64(stmt, 0);
	sqlite3_finalize(stmt);
	if (!ok) printf("sqlite error: %s\n", sqlite3_errmsg(db));
	sqlite3_close(db);
	printf("sqlite file database: %lld bytes of blobs after reopening\n", total);
	check("sqlite3 file database", ok && total == 100002);
}


struct Jpeg_error : jpeg_error_mgr { jmp_buf jmp; };

static void test_jpeg()
{
	jpeg_decompress_struct cinfo { };
	Jpeg_error jerr;
	cinfo.err = jpeg_std_error(&jerr);
	jerr.error_exit = [] (j_common_ptr c) {
		(*c->err->output_message)(c);
		longjmp(static_cast<Jpeg_error *>(c->err)->jmp, 1); };

	unsigned char *pixels = nullptr;
	if (setjmp(jerr.jmp)) {
		jpeg_destroy_decompress(&cinfo);
		free(pixels);
		check("jpeg-turbo decode", false);
		return;
	}

	jpeg_create_decompress(&cinfo);
	jpeg_mem_src(&cinfo, jpeg_data, sizeof(jpeg_data));
	jpeg_read_header(&cinfo, TRUE);
	cinfo.out_color_space = JCS_EXT_BGRA;
	jpeg_start_decompress(&cinfo);

	unsigned const w = cinfo.output_width, h = cinfo.output_height;
	pixels = (unsigned char *)malloc(w*h*4);
	while (cinfo.output_scanline < h) {
		JSAMPROW row = pixels + cinfo.output_scanline*w*4;
		jpeg_read_scanlines(&cinfo, &row, 1);
	}
	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);

	unsigned long sum = 0;
	for (unsigned i = 0; i < w*h*4; i++) sum += pixels[i];
	printf("libjpeg-turbo %d (libjpeg API %d): %ux%u, pixel sum %lu, first pixel BGRA %u %u %u %u\n",
	       LIBJPEG_TURBO_VERSION_NUMBER, JPEG_LIB_VERSION, w, h, sum,
	       pixels[0], pixels[1], pixels[2], pixels[3]);
	free(pixels);
	check("jpeg-turbo decode", w == 227 && h == 149 && sum > 0);
}


static void test_webp()
{
	int const v = WebPGetDecoderVersion();
	printf("libwebp decoder %d.%d.%d, demux %x, mux %x, sharpyuv %x\n",
	       v >> 16, (v >> 8) & 0xff, v & 0xff, WebPGetDemuxVersion(),
	       WebPGetMuxVersion(), SharpYuvGetVersion());

	int w = 0, h = 0;
	uint8_t *rgba = WebPDecodeRGBA(webp_data, sizeof(webp_data), &w, &h);
	unsigned long sum = 0;
	if (rgba)
		for (int i = 0; i < w*h*4; i++) sum += rgba[i];
	printf("libwebp decode: %dx%d, pixel sum %lu\n", w, h, sum);
	WebPFree(rgba);
	check("libwebp decode", rgba && w > 0 && h > 0 && sum > 0);

	WebPData data { webp_data, sizeof(webp_data) };
	WebPDemuxer *demux = WebPDemux(&data);
	uint32_t const cw = demux ? WebPDemuxGetI(demux, WEBP_FF_CANVAS_WIDTH)  : 0;
	uint32_t const ch = demux ? WebPDemuxGetI(demux, WEBP_FF_CANVAS_HEIGHT) : 0;
	uint32_t const frames = demux ? WebPDemuxGetI(demux, WEBP_FF_FRAME_COUNT) : 0;
	WebPDemuxDelete(demux);
	printf("libwebpdemux: canvas %ux%u, %u frame(s)\n", cw, ch, frames);
	check("libwebpdemux", (int)cw == w && (int)ch == h && frames == 1);

	WebPMux *mux = WebPMuxCreate(&data, 0);
	int num = 0;
	bool ok = mux && WebPMuxNumChunks(mux, WEBP_CHUNK_IMAGE, &num) == WEBP_MUX_OK;
	WebPMuxDelete(mux);
	printf("libwebpmux: %d image chunk(s)\n", num);
	check("libwebpmux", ok && num == 1);
}


static void test_wuffs()
{
	wuffs_gif__decoder *dec = (wuffs_gif__decoder *)calloc(sizeof__wuffs_gif__decoder(), 1);
	wuffs_base__status st = wuffs_gif__decoder__initialize(dec, sizeof__wuffs_gif__decoder(),
	                                                       WUFFS_VERSION, 0);
	wuffs_base__io_buffer src = wuffs_base__ptr_u8__reader((uint8_t *)gif_data, sizeof(gif_data), true);

	wuffs_base__image_config ic;
	if (wuffs_base__status__is_ok(&st))
		st = wuffs_gif__decoder__decode_image_config(dec, &ic, &src);

	uint32_t w = 0, h = 0;
	uint8_t *pixels = nullptr, *work = nullptr;
	if (wuffs_base__status__is_ok(&st)) {
		w = wuffs_base__pixel_config__width(&ic.pixcfg);
		h = wuffs_base__pixel_config__height(&ic.pixcfg);
		wuffs_base__pixel_config__set(&ic.pixcfg, WUFFS_BASE__PIXEL_FORMAT__BGRA_NONPREMUL,
		                              WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, w, h);
		pixels = (uint8_t *)calloc(w*h*4, 1);
		wuffs_base__pixel_buffer pb;
		st = wuffs_base__pixel_buffer__set_from_slice(&pb, &ic.pixcfg,
		                                              wuffs_base__make_slice_u8(pixels, w*h*4));
		uint64_t const work_len = wuffs_gif__decoder__workbuf_len(dec).max_incl;
		work = (uint8_t *)malloc(work_len ? work_len : 1);
		if (wuffs_base__status__is_ok(&st))
			st = wuffs_gif__decoder__decode_frame(dec, &pb, &src, WUFFS_BASE__PIXEL_BLEND__SRC,
			                                      wuffs_base__make_slice_u8(work, work_len), nullptr);
	}

	printf("wuffs GIF: %ux%u, status %s", w, h, st.repr ? st.repr : "ok");
	bool ok = wuffs_base__status__is_ok(&st) && w == 4 && h == 2;
	if (ok) {
		printf(", pixels (BGRA):");
		for (unsigned i = 0; i < 8; i++)
			printf(" %02x%02x%02x%02x", pixels[i*4], pixels[i*4+1], pixels[i*4+2], pixels[i*4+3]);
		/* first pixel red, second green, last of the second row red */
		ok = pixels[2] == 0xff && pixels[1] == 0 && pixels[5] == 0xff && pixels[28 + 2] == 0xff
		  && pixels[3] == 0xff;
	}
	printf("\n");
	free(work); free(pixels); free(dec);
	check("wuffs GIF decode", ok);
}


int main()
{
	test_simdutf();
	test_simdjson();
	test_zmij();
	test_fast_float();
	test_llvm_libc();
	test_sqlite();
	test_jpeg();
	test_webp();
	test_wuffs();

	printf("test-deps: %s (%d failed)\n", failed ? "FAILED" : "all ok", failed);
	return failed ? 1 : 0;
}
