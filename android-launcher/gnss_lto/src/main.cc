/*
 * \brief  gnss_lto: the GNSS assistance file of the phone's gpsd, once a day
 * \date   2026-12-16
 *
 * Broadcom's LTO file holds predicted orbits for 7 days. gpsd reads it
 * from its 'LtoDir' and needs much less time to its first fix with it. On
 * Android, the framework downloads the file, here this component does: it
 * checks the URL once a day with a conditional request, replaces the file
 * only by a complete, plausible new one, and keeps a manifest of what it
 * fetched and when it checked (see README).
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <libc/component.h>
#include <timer_session/connection.h>
#include <util/hid.h>
#include <util/string.h>

#include <curl/curl.h>
#include <openssl/evp.h>

#include <fcntl.h>
#include <stdio.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "lto.h"

namespace Gnss_lto {

	using namespace Genode;

	struct Main;
}


struct Gnss_lto::Main
{
	using Url   = String<256>;
	using Path  = String<128>;
	using Value = String<128>;

	Env &_env;

	Attached_rom_dataspace _config { _env, "config" };

	Url  const _url  = _config.node().attribute_value("url",
	                   Url("https://gllto.glpals.com/7day/v5/latest/lto2.dat"));
	Path const _file = _config.node().attribute_value("file", Path("/gnss/lto2.dat"));

	Path const _manifest_path { _file, ".manifest" };
	Path const _new_path      { _file, ".new" };

	/* what was fetched and when the URL was checked */
	struct Manifest
	{
		Url   url;
		Value etag;           /* the server's ETag of the file, with quotes */
		long  modified;       /* the server's Last-Modified, UTC seconds */
		Value sha256;         /* of the file */
		unsigned long size;
		long  fetched;        /* UTC seconds of the download */
		long  checked;        /* UTC seconds of the last successful check */
	};

	Manifest _manifest { };

	Timer::Connection _timer { _env };

	Signal_handler<Main> _timeout_handler { _env.ep(), *this, &Main::_handle_timeout };

	Lto::Retry _retry { };

	static Value _utc(long t)
	{
		char buf[Lto::Utc::LEN];
		Lto::Utc::format(t, buf);
		return Value(Cstring(buf));
	}

	void _read_manifest()
	{
		char buf[2048];
		int const fd = open(_manifest_path.string(), O_RDONLY);
		if (fd < 0)
			return;

		ssize_t const n = read(fd, buf, sizeof(buf));
		close(fd);
		if (n <= 0)
			return;

		Node const node(Const_byte_range_ptr(buf, size_t(n)));
		if (!node.has_type("lto_manifest"))
			return;

		_manifest = {
			.url      = node.attribute_value("url",    Url()),
			.etag     = node.attribute_value("etag",   Value()),
			.modified = Lto::Utc::parse(node.attribute_value("last_modified", Value()).string()),
			.sha256   = node.attribute_value("sha256", Value()),
			.size     = node.attribute_value("size",   0UL),
			.fetched  = Lto::Utc::parse(node.attribute_value("fetched", Value()).string()),
			.checked  = Lto::Utc::parse(node.attribute_value("checked", Value()).string()),
		};
	}

	/* written to a new file, renamed over the old one */
	void _write_manifest()
	{
		char buf[2048];
		Generator::generate({ buf, sizeof(buf) }, "lto_manifest", [&] (Generator &g) {
			g.attribute("url",           _manifest.url);
			g.attribute("size",          _manifest.size);
			g.attribute("sha256",        _manifest.sha256);
			g.attribute("etag",          _manifest.etag);
			g.attribute("last_modified", _utc(_manifest.modified));
			g.attribute("fetched",       _utc(_manifest.fetched));
			g.attribute("checked",       _utc(_manifest.checked));
		}).with_result(
			[&] (size_t n) {
				Path const tmp { _manifest_path, ".new" };
				int const fd = open(tmp.string(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
				bool ok = fd >= 0 && write(fd, buf, n) == ssize_t(n);
				if (fd >= 0) ok &= close(fd) == 0;
				if (ok && rename(tmp.string(), _manifest_path.string()) == 0)
					return;
				error("cannot write the manifest ", _manifest_path);
				unlink(tmp.string());
			},
			[&] (Buffer_error) { error("manifest exceeds its buffer"); });
	}

	/* SHA-256 in hex and the size of a file, an empty value if unreadable */
	static Value _sha256(char const *path, unsigned long &size)
	{
		size = 0;
		int const fd = open(path, O_RDONLY);
		if (fd < 0)
			return { };

		EVP_MD_CTX *ctx = EVP_MD_CTX_new();
		EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);

		static char chunk[16*1024];
		ssize_t n;
		while ((n = read(fd, chunk, sizeof(chunk))) > 0) {
			EVP_DigestUpdate(ctx, chunk, size_t(n));
			size += (unsigned long)n;
		}
		close(fd);

		unsigned char md[EVP_MAX_MD_SIZE];
		unsigned len = 0;
		EVP_DigestFinal_ex(ctx, md, &len);
		EVP_MD_CTX_free(ctx);

		if (n < 0)
			return { };

		char hex[2*EVP_MAX_MD_SIZE + 1] { };
		for (unsigned i = 0; i < len; i++)
			snprintf(hex + 2*i, 3, "%02x", md[i]);
		return Value(Cstring(hex));
	}

	/* the file is there, as the manifest describes it */
	bool _file_valid() const
	{
		unsigned long size = 0;
		Value const sha = _sha256(_file.string(), size);
		return sha.length() > 1 && sha == _manifest.sha256 && size == _manifest.size;
	}

	struct Download
	{
		int           fd;
		unsigned long size;
		Value         etag;
	};

	static size_t _write_cb(char *ptr, size_t size, size_t nmemb, void *data)
	{
		Download &d = *static_cast<Download *>(data);
		size_t const n = size*nmemb;
		if (d.size + n > Lto::MAX_SIZE)
			return 0;
		if (write(d.fd, ptr, n) != ssize_t(n))
			return 0;
		d.size += n;
		return n;
	}

	/* the ETag of the response, also of a 304 */
	static size_t _header_cb(char *ptr, size_t size, size_t nmemb, void *data)
	{
		Download &d = *static_cast<Download *>(data);
		size_t const n = size*nmemb;
		size_t const tag_len = 5;
		if (n > tag_len + 1 && !strncasecmp(ptr, "etag:", tag_len)) {
			char const *v = ptr + tag_len;
			size_t len = n - tag_len;
			for (; len && (*v == ' ' || *v == '\t'); v++, len--);
			for (; len && (v[len - 1] == '\r' || v[len - 1] == '\n' || v[len - 1] == ' '); len--);
			d.etag = Value(Cstring(v, len));
		}
		return n;
	}

	enum class Result { FETCHED, UNCHANGED, FAILED };

	Result _fetch(long now, bool conditional)
	{
		CURL *curl = curl_easy_init();
		if (!curl) {
			error("cannot initialize libcurl");
			return Result::FAILED;
		}

		int const fd = open(_new_path.string(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (fd < 0) {
			error("cannot create ", _new_path);
			curl_easy_cleanup(curl);
			return Result::FAILED;
		}

		Download d { .fd = fd, .size = 0, .etag = { } };

		curl_easy_setopt(curl, CURLOPT_URL,            _url.string());
		curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
		curl_easy_setopt(curl, CURLOPT_NOSIGNAL,       1L);
		curl_easy_setopt(curl, CURLOPT_FAILONERROR,    1L);
		curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
		curl_easy_setopt(curl, CURLOPT_TIMEOUT,        300L);
		curl_easy_setopt(curl, CURLOPT_FILETIME,       1L);
		curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,  _write_cb);
		curl_easy_setopt(curl, CURLOPT_WRITEDATA,      &d);
		curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, _header_cb);
		curl_easy_setopt(curl, CURLOPT_HEADERDATA,     &d);

		/*
		 * Conditional by the ETag only: with a time condition, curl drops
		 * the body of a 200 that is not newer, from a server that ignores
		 * If-Modified-Since. Without an ETag, the file is fetched anew.
		 */
		curl_slist *headers = nullptr;
		if (conditional && _manifest.etag.length() > 1) {
			Value const h { "If-None-Match: ", _manifest.etag };
			headers = curl_slist_append(headers, h.string());
			curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
		}

		CURLcode const res = curl_easy_perform(curl);

		long code = 0;
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
		curl_off_t modified = -1;
		curl_easy_getinfo(curl, CURLINFO_FILETIME_T, &modified);

		curl_slist_free_all(headers);
		curl_easy_cleanup(curl);

		bool const closed = close(fd) == 0;

		auto failed = [&] (auto &&... reason) {
			error(_url, ": ", reason...);
			unlink(_new_path.string());
			return Result::FAILED;
		};

		if (res != CURLE_OK)
			return failed(curl_easy_strerror(res), " (HTTP ", code, ")");

		if (code == 304) {
			unlink(_new_path.string());
			_manifest.checked = now;
			return Result::UNCHANGED;
		}

		if (code != 200)
			return failed("HTTP ", code);

		if (!closed || !Lto::plausible_size(d.size))
			return failed("implausible size ", d.size);

		unsigned long size = 0;
		Value const sha = _sha256(_new_path.string(), size);
		if (size != d.size)
			return failed("written ", size, " of ", d.size, " bytes");

		if (rename(_new_path.string(), _file.string()) != 0)
			return failed("cannot rename ", _new_path, " to ", _file);

		_manifest = {
			.url      = _url,
			.etag     = d.etag,
			.modified = modified > 0 ? long(modified) : 0,
			.sha256   = sha,
			.size     = size,
			.fetched  = now,
			.checked  = now,
		};
		return Result::FETCHED;
	}

	void _schedule(long s)
	{
		_timer.trigger_once(uint64_t(s)*1000*1000);
	}

	void _check()
	{
		long const now = long(time(nullptr));

		bool const valid = _file_valid();

		Lto::Check const check { .file_valid = valid,
		                         .same_url   = _manifest.url == _url,
		                         .checked    = _manifest.checked };

		long const due_in = check.due_in(now);
		if (due_in > 0) {
			_schedule(due_in);
			return;
		}

		switch (_fetch(now, valid && check.same_url)) {

		case Result::FETCHED:
			_write_manifest();
			log(_file, ": ", _manifest.size, " bytes of ", _utc(_manifest.modified),
			    " UTC from ", _url);
			_retry.reset();
			_schedule(Lto::DAY_S);
			return;

		case Result::UNCHANGED:
			_write_manifest();
			log(_file, ": unchanged since ", _utc(_manifest.modified), " UTC");
			_retry.reset();
			_schedule(Lto::DAY_S);
			return;

		case Result::FAILED:
			long const s = _retry.next_s();
			log("next try in ", s, " s");
			_schedule(s);
			return;
		}
	}

	void _handle_timeout() { Libc::with_libc([&] { _check(); }); }

	Main(Env &env) : _env(env)
	{
		curl_global_init(CURL_GLOBAL_DEFAULT);

		_timer.sigh(_timeout_handler);

		_read_manifest();
		if (_manifest.checked)
			log(_file, ": fetched ", _utc(_manifest.fetched), " UTC, checked ",
			    _utc(_manifest.checked), " UTC");

		_check();
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	Libc::with_libc([&] { static Gnss_lto::Main main(env); });
}
