/*
 * \brief  cell_location: a position from the cells of the modem
 * \date   2026-12-19
 *
 * Reads the cells of rild_modem (ROM 'cell_info'), looks the ones with a
 * global id up in the cell database and reports their estimate
 * (estimate.h) as 'cell_position':
 *
 *   network_position | latitude: 47.3825000 | longitude: 8.5400000
 *                    | accuracy_m: 500 | source: cell | count: 2
 *   + attribution | text: ... | source: ... | license: ...
 *
 * or an empty 'network_position' when no cell is known. The database is
 * the SQLite file 'db' (/store/location/cells.db) that cellid_import of the
 * pkg 'cellid' writes from the user's download of OpenCellID: the table
 * 'cells' (rat, mcc, mnc, area, cell, latitude, longitude, range_m, ...)
 * and the credit of the data in 'meta', which every report that used it
 * carries (attribution.h). The file is opened for each lookup, read only:
 * an import replaces it as a whole.
 *
 * A cell that the database does not know comes from the cells the phone
 * learned itself (learning.h), the SQLite file 'learned'
 * (/store/location/learned.db), apart from the import: while GNSS has a
 * fix of 50 m or better (ROM 'gnss_state'), the serving cell gets the fix,
 * at most every 30 s, into its table 'learned' (the mean, the bounding box
 * of the fixes, their count, the UTC of the last). Its positions stay on
 * the phone.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <libc/component.h>
#include <os/reporter.h>
#include <timer_session/connection.h>

#include <stdio.h>
#include <sys/stat.h>

#include <sqlite3.h>

#include <location/attribution.h>
#include <location/estimate.h>
#include <location/fusion.h>
#include <location/learning.h>

namespace Cell_location {

	using namespace Genode;
	using namespace Location;

	struct Main;
}


struct Cell_location::Main
{
	using Value = String<32>;
	using Path  = String<256>;

	enum { MAX_CELLS = 32 };

	Env &_env;

	Attached_rom_dataspace _config    { _env, "config" };
	Attached_rom_dataspace _cell_info { _env, "cell_info" };
	Attached_rom_dataspace _gnss      { _env, "gnss_state" };

	Timer::Connection _timer { _env };

	Path const _db_path      = _config.node().attribute_value("db", Path("/store/location/cells.db"));
	Path const _learned_path = _config.node().attribute_value("learned", Path("/store/location/learned.db"));

	Expanding_reporter _reporter { _env, "network_position", "cell_position" };

	Signal_handler<Main> _handler      { _env.ep(), *this, &Main::_handle };
	Signal_handler<Main> _gnss_handler { _env.ep(), *this, &Main::_handle_gnss };

	struct Key
	{
		Value    rat { };
		unsigned mcc = 0, mnc = 0;
		uint64_t area = 0, id = 0;

		bool valid() const { return mcc && id; }

		bool operator == (Key const &o) const {
			return rat == o.rat && mcc == o.mcc && mnc == o.mnc && area == o.area && id == o.id; }
	};

	/* the cell's area and global id by the names of its RAT */
	static Key _key(Node const &c)
	{
		Key k { };
		k.rat  = c.attribute_value("rat", Value());
		k.mcc  = c.attribute_value("mcc", 0U);
		k.mnc  = c.attribute_value("mnc", 0U);
		k.area = c.attribute_value("tac", c.attribute_value("lac", 0ULL));
		k.id   = c.attribute_value("ci", c.attribute_value("nci", c.attribute_value("cid", 0ULL)));
		return k;
	}

	/* the signal in dBm, -100 if the modem did not tell */
	static int _dbm(Node const &c)
	{
		char const *names[] { "rsrp", "ss_rsrp", "rscp", "rssi" };
		for (char const *n : names)
			if (c.has_attribute(n)) return c.attribute_value(n, -100);
		return -100;
	}

	static void _bind(sqlite3_stmt *s, Key const &key)
	{
		sqlite3_reset(s);
		sqlite3_bind_int  (s, 1, int(key.mcc));
		sqlite3_bind_int  (s, 2, int(key.mnc));
		sqlite3_bind_int64(s, 3, sqlite3_int64(key.area));
		sqlite3_bind_int64(s, 4, sqlite3_int64(key.id));
		sqlite3_bind_text (s, 5, key.rat.string(), -1, SQLITE_TRANSIENT);
	}

	static bool _lookup(sqlite3_stmt *s, Key const &key, Transmitter &t)
	{
		if (!s) return false;
		_bind(s, key);
		if (sqlite3_step(s) != SQLITE_ROW)
			return false;
		t.pos     = { sqlite3_column_double(s, 0), sqlite3_column_double(s, 1) };
		t.range_m = sqlite3_column_type(s, 2) == SQLITE_NULL ? 1000.0 : sqlite3_column_double(s, 2);
		return true;
	}

	/* the learned cell of 'key', none with 0 samples */
	static Learned_cell _learned(sqlite3_stmt *s, Key const &key)
	{
		Learned_cell c { };
		if (!s) return c;
		_bind(s, key);
		if (sqlite3_step(s) != SQLITE_ROW)
			return c;
		c.mean       = { sqlite3_column_double(s, 0), sqlite3_column_double(s, 1) };
		c.south_west = { sqlite3_column_double(s, 2), sqlite3_column_double(s, 3) };
		c.north_east = { sqlite3_column_double(s, 4), sqlite3_column_double(s, 5) };
		c.samples    = unsigned(sqlite3_column_int(s, 6));
		return c;
	}

	static constexpr char const *LEARNED_SELECT =
		"SELECT latitude, longitude, south, west, north, east, samples FROM learned"
		" WHERE mcc = ?1 AND mnc = ?2 AND area = ?3 AND cell = ?4 AND rat = ?5";

	/* the learned cells, read only, nullptr if there are none yet */
	sqlite3 *_open_learned_ro()
	{
		struct stat st { };
		sqlite3 *db = nullptr;
		if (stat(_learned_path.string(), &st) != 0
		 || sqlite3_open_v2(_learned_path.string(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
			if (db) sqlite3_close(db);
			return nullptr;
		}
		return db;
	}

	static Attribution::Text _meta(sqlite3 *db, char const *key)
	{
		Attribution::Text v { };
		sqlite3_stmt *s = nullptr;
		if (sqlite3_prepare_v2(db, "SELECT value FROM meta WHERE key = ?1", -1, &s, nullptr) == SQLITE_OK) {
			sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
			if (sqlite3_step(s) == SQLITE_ROW)
				v = Attribution::Text(Cstring((char const *)sqlite3_column_text(s, 0)));
		}
		sqlite3_finalize(s);
		return v;
	}

	static String<24> _fmt(char const *f, double v)
	{
		char buf[24];
		snprintf(buf, sizeof(buf), f, v);
		return String<24>(Cstring(buf));
	}

	unsigned _last_count = ~0U;
	bool     _db_missing_logged = false;

	void _handle()
	{
		Libc::with_libc([&] { _lookup_cells(); });
	}

	void _lookup_cells()
	{
		_cell_info.update();

		Transmitter t[MAX_CELLS];
		unsigned n = 0;
		Attribution credit { };

		sqlite3 *db = nullptr;
		struct stat st { };
		bool const have_db = stat(_db_path.string(), &st) == 0
		                  && sqlite3_open_v2(_db_path.string(), &db, SQLITE_OPEN_READONLY,
		                                     nullptr) == SQLITE_OK;
		if (!have_db && !_db_missing_logged) {
			log("no cell database ", _db_path, " (lf cellid import)");
			_db_missing_logged = true;
		}
		if (have_db) _db_missing_logged = false;

		sqlite3_stmt *s = nullptr;
		if (have_db && sqlite3_prepare_v2(db,
		    "SELECT latitude, longitude, range_m FROM cells"
		    " WHERE mcc = ?1 AND mnc = ?2 AND area = ?3 AND cell = ?4 AND rat = ?5",
		    -1, &s, nullptr) != SQLITE_OK)
			s = nullptr;

		sqlite3      *learned_db = _open_learned_ro();
		sqlite3_stmt *ls         = nullptr;
		if (learned_db && sqlite3_prepare_v2(learned_db, LEARNED_SELECT, -1, &ls, nullptr) != SQLITE_OK)
			ls = nullptr;

		unsigned from_db = 0;
		_cell_info.node().for_each_sub_node("cell", [&] (Node const &c) {
			Key const k = _key(c);
			if (n >= MAX_CELLS || !k.valid())
				return;
			if (_lookup(s, k, t[n])) {
				from_db++;
			} else {
				Learned_cell const l = _learned(ls, k);
				if (!l.samples) return;
				t[n].pos     = l.mean;
				t[n].range_m = Learning::range_m(l);
			}
			t[n].weight = weight_of_dbm(_dbm(c));
			n++;
		});
		if (from_db)
			credit = { _meta(db, "attribution_text"), _meta(db, "attribution_source"),
			           _meta(db, "attribution_license"), _meta(db, "attribution_changes") };

		sqlite3_finalize(ls);
		if (learned_db) sqlite3_close(learned_db);
		sqlite3_finalize(s);
		if (db) sqlite3_close(db);

		Estimate const e = estimate(t, n);

		if (n != _last_count)
			log(n, " known cell", n == 1 ? "" : "s");
		_last_count = n;

		_reporter.generate([&] (Generator &g) {
			if (!e.valid) return;
			g.attribute("latitude",   _fmt("%.7f", e.pos.latitude));
			g.attribute("longitude",  _fmt("%.7f", e.pos.longitude));
			g.attribute("accuracy_m", unsigned(e.accuracy_m + 0.5));
			g.attribute("source",     "cell");
			g.attribute("count",      e.count);
			credit.generate(g);
		});
	}

	/*
	 * Learning
	 */

	Key      _taught_key { };
	uint64_t _taught_ms  = 0;
	bool     _learn_error_logged = false;

	void _handle_gnss()
	{
		Libc::with_libc([&] { _learn(); });
	}

	/* the serving cell with a global id, invalid if there is none */
	Key _serving_cell()
	{
		Key serving { };
		_cell_info.node().for_each_sub_node("cell", [&] (Node const &c) {
			if (!serving.valid() && c.attribute_value("serving", false))
				serving = _key(c); });
		return serving;
	}

	void _learn()
	{
		_gnss.update();
		_cell_info.update();

		Node const &g = _gnss.node();
		if (g.attribute_value("fix", Value("none")) == "none"
		 || !g.has_attribute("latitude") || !g.has_attribute("longitude")
		 || !Learning::fix_usable(gnss_accuracy_m(g.attribute_value("hdop", 0.0))))
			return;

		Key const key = _serving_cell();
		if (!key.valid())
			return;

		uint64_t const now_ms = _timer.elapsed_ms();
		if (key == _taught_key && now_ms - _taught_ms < Learning::MIN_INTERVAL_MS)
			return;

		Position const fix { g.attribute_value("latitude", 0.0), g.attribute_value("longitude", 0.0) };
		using Utc = String<32>;
		Utc const utc = g.attribute_value("utc", Utc());

		if (_store(key, fix, utc)) {
			_taught_key = key;
			_taught_ms  = now_ms;
			_learn_error_logged = false;
		}
	}

	/* the cell with one more fix into the learned cells */
	bool _store(Key const &key, Position fix, String<32> const &utc)
	{
		sqlite3 *db = nullptr;
		auto failed = [&] (char const *what) {
			if (!_learn_error_logged)
				error("learned cells ", _learned_path, ": ", what, ": ",
				      db ? sqlite3_errmsg(db) : "-");
			_learn_error_logged = true;
			if (db) sqlite3_close(db);
			return false;
		};

		if (sqlite3_open_v2(_learned_path.string(), &db,
		                    SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK)
			return failed("open");

		if (sqlite3_exec(db,
		    "CREATE TABLE IF NOT EXISTS learned(rat TEXT NOT NULL, mcc INTEGER NOT NULL,"
		    " mnc INTEGER NOT NULL, area INTEGER NOT NULL, cell INTEGER NOT NULL,"
		    " latitude REAL NOT NULL, longitude REAL NOT NULL, south REAL NOT NULL,"
		    " west REAL NOT NULL, north REAL NOT NULL, east REAL NOT NULL,"
		    " samples INTEGER NOT NULL, updated TEXT,"
		    " PRIMARY KEY(mcc, mnc, area, cell, rat)) WITHOUT ROWID",
		    nullptr, nullptr, nullptr) != SQLITE_OK)
			return failed("create");

		sqlite3_stmt *sel = nullptr;
		if (sqlite3_prepare_v2(db, LEARNED_SELECT, -1, &sel, nullptr) != SQLITE_OK)
			return failed("select");
		Learned_cell const before = _learned(sel, key);
		sqlite3_finalize(sel);

		Learned_cell const c = Learning::with_fix(before, fix);

		sqlite3_stmt *ins = nullptr;
		if (sqlite3_prepare_v2(db,
		    "INSERT OR REPLACE INTO learned VALUES (?5, ?1, ?2, ?3, ?4,"
		    " ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13)", -1, &ins, nullptr) != SQLITE_OK)
			return failed("insert");
		_bind(ins, key);
		sqlite3_bind_double(ins,  6, c.mean.latitude);
		sqlite3_bind_double(ins,  7, c.mean.longitude);
		sqlite3_bind_double(ins,  8, c.south_west.latitude);
		sqlite3_bind_double(ins,  9, c.south_west.longitude);
		sqlite3_bind_double(ins, 10, c.north_east.latitude);
		sqlite3_bind_double(ins, 11, c.north_east.longitude);
		sqlite3_bind_int   (ins, 12, int(c.samples));
		sqlite3_bind_text  (ins, 13, utc.string(), -1, SQLITE_TRANSIENT);
		bool const ok = sqlite3_step(ins) == SQLITE_DONE;
		sqlite3_finalize(ins);
		if (!ok)
			return failed("write");
		sqlite3_close(db);

		if (before.samples == 0)
			log("learned cell ", key.rat, " ", key.mcc, "/", key.mnc, "/", key.area, "/", key.id);
		return true;
	}

	Main(Env &env) : _env(env)
	{
		_cell_info.sigh(_handler);
		_gnss.sigh(_gnss_handler);
		_lookup_cells();
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	Libc::with_libc([&] { static Cell_location::Main main(env); });
}
