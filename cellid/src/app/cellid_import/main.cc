/*
 * \brief  cellid_import: OpenCellID's cells into the cell database of the
 *         phone
 * \date   2026-12-19
 *
 * The user downloads OpenCellID's files with their own key (a country,
 * e.g. 228.csv.gz, the full file, or a daily diff) and puts them into the
 * import directory, /location/import of the store ('lf cellid import').
 * The component watches the directory and imports each file into the
 * database /location/cells.db (SQLite), which cell_location of the pkg
 * 'location' reads:
 *
 *   cells    | rat | mcc | mnc | area | cell | unit | latitude | longitude
 *            | range_m | samples | updated      (key: mcc mnc area cell rat)
 *   meta     | key | value   (the attribution of the data)
 *   imports  | file | time | rows | added | changed
 *
 * 'rat' as rild_modem's 'cell_info' names it (gsm, wcdma, lte, nr; CDMA is
 * left out), the rest as OpenCellID has it. A cell already there takes the
 * row only if it is not older ('updated'): a country's file again or a
 * diff updates the database. The import works on a copy, which then
 * replaces the database: a reader never sees a half-written one. The file
 * is removed afterwards, also if it failed.
 *
 * The state is the report 'cell_db' (channel), with the last import:
 *
 *   cell_db | cells: 45910 | imports: 1
 *   + country | mcc: 228 | cells: 45910
 *   + import | file: 228.csv.gz | state: done | rows: 45911 | added: 45910
 *            | changed: 0 | skipped: 1
 *   + attribution | text: ... | source: ... | license: ...
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <base/heap.h>
#include <libc/component.h>
#include <os/reporter.h>
#include <os/vfs.h>

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <sqlite3.h>
#include <zlib.h>

#include <cellid/opencellid.h>

namespace Cellid {

	using namespace Genode;

	struct Main;
}


struct Cellid::Main
{
	using Path  = String<256>;
	using Name  = String<128>;
	using Error = String<160>;

	Env &_env;

	Heap _heap { _env.ram(), _env.rm() };

	Attached_rom_dataspace _config { _env, "config" };

	/* the directory of the database in the libc's VFS */
	Path const _dir    = _config.node().attribute_value("dir", Path("/store/location"));
	Path const _db     { _dir, "/cells.db" };
	Path const _tmp    { _dir, "/.cells.db.new" };
	Path const _import { _dir, "/import" };

	/* the import directory in the VFS of the watch (no leading '/') */
	Path const _watch_path = _config.node().attribute_value("watch", Path("store/location/import"));

	Root_directory _root = _config.node().with_sub_node("vfs",
		[&] (Node const &vfs) -> Root_directory { return { _env, _heap, vfs }; },
		[&] () -> Root_directory { return { _env, _heap, Node() }; });

	Constructible<Watch_handler<Main>> _watch { };

	Expanding_reporter _reporter { _env, "cell_db", "cell_db" };

	struct Import
	{
		Name     file;
		Error    error;      /* empty: done */
		unsigned rows, added, changed, skipped;
	};

	Constructible<Import> _last { };
	unsigned _seq = 0;

	static bool _copy(char const *from, char const *to)
	{
		int const in = open(from, O_RDONLY);
		if (in < 0) return false;
		int const out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		bool ok = out >= 0;
		static char buf[64*1024];
		for (ssize_t n; ok && (n = read(in, buf, sizeof(buf))) > 0; )
			ok = write(out, buf, size_t(n)) == n;
		close(in);
		if (out >= 0) close(out);
		return ok;
	}

	static bool _exec(sqlite3 *db, char const *sql, Error &error)
	{
		char *msg = nullptr;
		if (sqlite3_exec(db, sql, nullptr, nullptr, &msg) == SQLITE_OK)
			return true;
		error = Error(msg ? msg : "sqlite error");
		sqlite3_free(msg);
		return false;
	}

	static constexpr char const *_schema =
		"CREATE TABLE IF NOT EXISTS cells(rat TEXT NOT NULL, mcc INTEGER NOT NULL,"
		" mnc INTEGER NOT NULL, area INTEGER NOT NULL, cell INTEGER NOT NULL,"
		" unit INTEGER, latitude REAL NOT NULL, longitude REAL NOT NULL,"
		" range_m INTEGER, samples INTEGER, updated INTEGER,"
		" PRIMARY KEY(mcc, mnc, area, cell, rat)) WITHOUT ROWID;"
		"CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT);"
		"CREATE TABLE IF NOT EXISTS imports(file TEXT, time INTEGER,"
		" rows INTEGER, added INTEGER, changed INTEGER);";

	static constexpr char const *_upsert =
		"INSERT INTO cells(rat, mcc, mnc, area, cell, unit, latitude, longitude,"
		" range_m, samples, updated) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)"
		" ON CONFLICT(mcc, mnc, area, cell, rat) DO UPDATE SET unit = excluded.unit,"
		" latitude = excluded.latitude, longitude = excluded.longitude,"
		" range_m = excluded.range_m, samples = excluded.samples,"
		" updated = excluded.updated WHERE excluded.updated >= cells.updated";

	static long long _count(sqlite3 *db)
	{
		long long n = 0;
		sqlite3_stmt *s = nullptr;
		if (sqlite3_prepare_v2(db, "SELECT count(*) FROM cells", -1, &s, nullptr) == SQLITE_OK
		 && sqlite3_step(s) == SQLITE_ROW)
			n = sqlite3_column_int64(s, 0);
		sqlite3_finalize(s);
		return n;
	}

	/* the rows of 'file' into the copy of the database */
	bool _import_rows(sqlite3 *db, char const *file, Import &imp)
	{
		gzFile const in = gzopen(file, "rb");
		if (!in) { imp.error = "cannot open the file"; return false; }

		sqlite3_stmt *s = nullptr;
		if (sqlite3_prepare_v2(db, _upsert, -1, &s, nullptr) != SQLITE_OK) {
			imp.error = Error(sqlite3_errmsg(db));
			gzclose(in);
			return false;
		}

		long long const before = _count(db);
		unsigned changes = 0;
		static char line[1024];
		bool ok = true;
		while (ok && gzgets(in, line, sizeof(line))) {
			Opencellid::Row r { };
			char const *rat = Opencellid::parse(line, r) ? Opencellid::rat_of_radio(r.radio) : nullptr;
			if (!rat) { imp.skipped++; continue; }

			sqlite3_bind_text (s,  1, rat, -1, SQLITE_STATIC);
			sqlite3_bind_int  (s,  2, int(r.mcc));
			sqlite3_bind_int  (s,  3, int(r.net));
			sqlite3_bind_int64(s,  4, sqlite3_int64(r.area));
			sqlite3_bind_int64(s,  5, sqlite3_int64(r.cell));
			if (r.unit >= 0) sqlite3_bind_int(s, 6, r.unit);
			else             sqlite3_bind_null(s, 6);
			sqlite3_bind_double(s, 7, r.lat);
			sqlite3_bind_double(s, 8, r.lon);
			sqlite3_bind_int  (s,  9, int(r.range));
			sqlite3_bind_int  (s, 10, int(r.samples));
			sqlite3_bind_int64(s, 11, sqlite3_int64(r.updated));

			if (sqlite3_step(s) != SQLITE_DONE) {
				imp.error = Error(sqlite3_errmsg(db));
				ok = false;
			}
			changes += unsigned(sqlite3_changes(db));
			sqlite3_reset(s);
			imp.rows++;
		}
		int gz_err = 0;
		gzerror(in, &gz_err);
		if (ok && gz_err != Z_OK && gz_err != Z_STREAM_END) {
			imp.error = "the file is broken (gzip)";
			ok = false;
		}
		sqlite3_finalize(s);
		gzclose(in);

		imp.added   = unsigned(_count(db) - before);
		imp.changed = changes - imp.added;
		if (ok && !imp.rows) { imp.error = "no rows of OpenCellID in the file"; ok = false; }
		return ok;
	}

	void _record(sqlite3 *db, Import const &imp)
	{
		sqlite3_stmt *s = nullptr;
		char const *meta[][2] = {
			{ "attribution_text",    Opencellid::ATTRIBUTION_TEXT },
			{ "attribution_source",  Opencellid::ATTRIBUTION_SOURCE },
			{ "attribution_license", Opencellid::ATTRIBUTION_LICENSE } };
		if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO meta VALUES(?1, ?2)", -1, &s, nullptr) == SQLITE_OK)
			for (auto const &m : meta) {
				sqlite3_bind_text(s, 1, m[0], -1, SQLITE_STATIC);
				sqlite3_bind_text(s, 2, m[1], -1, SQLITE_STATIC);
				sqlite3_step(s);
				sqlite3_reset(s);
			}
		sqlite3_finalize(s);

		if (sqlite3_prepare_v2(db, "INSERT INTO imports VALUES(?1, ?2, ?3, ?4, ?5)", -1, &s, nullptr) == SQLITE_OK) {
			sqlite3_bind_text (s, 1, imp.file.string(), -1, SQLITE_TRANSIENT);
			sqlite3_bind_int64(s, 2, sqlite3_int64(time(nullptr)));
			sqlite3_bind_int  (s, 3, int(imp.rows));
			sqlite3_bind_int  (s, 4, int(imp.added));
			sqlite3_bind_int  (s, 5, int(imp.changed));
			sqlite3_step(s);
		}
		sqlite3_finalize(s);
	}

	void _import_file(Name const &name)
	{
		Path const file { _import, "/", name };
		Import imp { name, Error(), 0, 0, 0, 0 };

		unlink(_tmp.string());
		struct stat st { };
		bool const exists = stat(_db.string(), &st) == 0;
		if (exists && !_copy(_db.string(), _tmp.string()))
			imp.error = "cannot copy the database";

		sqlite3 *db = nullptr;
		if (!imp.error.valid() && sqlite3_open(_tmp.string(), &db) != SQLITE_OK)
			imp.error = Error(db ? sqlite3_errmsg(db) : "cannot open the database");

		bool ok = !imp.error.valid()
		       && _exec(db, "PRAGMA journal_mode = OFF; PRAGMA synchronous = OFF;", imp.error)
		       && _exec(db, _schema, imp.error)
		       && _exec(db, "BEGIN", imp.error)
		       && _import_rows(db, file.string(), imp);
		if (ok) {
			_record(db, imp);
			ok = _exec(db, "COMMIT", imp.error);
		}
		if (db) sqlite3_close(db);

		/* the copy replaces the database */
		if (ok && rename(_tmp.string(), _db.string()) != 0) {
			unlink(_db.string());
			if (rename(_tmp.string(), _db.string()) != 0) {
				imp.error = "cannot replace the database";
				ok = false;
			}
		}
		if (!ok) unlink(_tmp.string());
		unlink(file.string());

		if (ok)
			log("imported ", name, ": ", imp.rows, " rows, ", imp.added, " cells added, ",
			    imp.changed, " changed, ", imp.skipped, " lines skipped");
		else
			error("import of ", name, " failed: ", imp.error);

		_last.construct(imp);
		_seq++;
	}

	void _report()
	{
		sqlite3 *db = nullptr;
		struct stat st { };
		if (stat(_db.string(), &st) == 0)
			sqlite3_open_v2(_db.string(), &db, SQLITE_OPEN_READONLY, nullptr);

		_reporter.generate([&] (Generator &g) {
			g.attribute("seq", _seq);
			g.attribute("cells", db ? _count(db) : 0LL);

			sqlite3_stmt *s = nullptr;
			if (db && sqlite3_prepare_v2(db, "SELECT mcc, count(*) FROM cells GROUP BY mcc",
			                             -1, &s, nullptr) == SQLITE_OK)
				while (sqlite3_step(s) == SQLITE_ROW)
					g.node("country", [&] {
						g.attribute("mcc",   sqlite3_column_int(s, 0));
						g.attribute("cells", sqlite3_column_int64(s, 1)); });
			sqlite3_finalize(s);

			if (_last.constructed())
				g.node("import", [&] {
					g.attribute("file",  _last->file);
					g.attribute("state", _last->error.valid() ? "failed" : "done");
					if (_last->error.valid())
						g.attribute("error", _last->error);
					g.attribute("rows",    _last->rows);
					g.attribute("added",   _last->added);
					g.attribute("changed", _last->changed);
					g.attribute("skipped", _last->skipped);
				});

			if (db)
				g.node("attribution", [&] {
					g.attribute("text",    Opencellid::ATTRIBUTION_TEXT);
					g.attribute("source",  Opencellid::ATTRIBUTION_SOURCE);
					g.attribute("license", Opencellid::ATTRIBUTION_LICENSE); });
		});
		if (db) sqlite3_close(db);
	}

	/* each file of the import directory, but hidden ones (being copied) */
	void _handle_watch()
	{
		Libc::with_libc([&] {
			bool imported = false;
			for (;;) {
				Name next { };
				if (DIR *d = opendir(_import.string())) {
					while (dirent *e = readdir(d))
						if (e->d_name[0] != '.' && e->d_type == DT_REG) {
							next = Name(Cstring(e->d_name));
							break;
						}
					closedir(d);
				}
				if (!next.valid()) break;
				_import_file(next);
				imported = true;
			}
			if (imported) _report();
		});
	}

	Main(Env &env) : _env(env)
	{
		mkdir(_dir.string(), 0755);
		mkdir(_import.string(), 0755);
		_report();
		_watch.construct(_env.ep(), _root, _watch_path, *this, &Main::_handle_watch);
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	Libc::with_libc([&] { static Cellid::Main main(env); });
}
