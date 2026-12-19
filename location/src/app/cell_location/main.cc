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
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <libc/component.h>
#include <os/reporter.h>

#include <stdio.h>
#include <sys/stat.h>

#include <sqlite3.h>

#include <location/attribution.h>
#include <location/estimate.h>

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

	Path const _db_path = _config.node().attribute_value("db", Path("/store/location/cells.db"));

	Expanding_reporter _reporter { _env, "network_position", "cell_position" };

	Signal_handler<Main> _handler { _env.ep(), *this, &Main::_handle };

	struct Key
	{
		Value    rat { };
		unsigned mcc = 0, mnc = 0;
		uint64_t area = 0, id = 0;

		bool valid() const { return mcc && id; }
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

	static bool _lookup(sqlite3_stmt *s, Key const &key, Transmitter &t)
	{
		sqlite3_reset(s);
		sqlite3_bind_int  (s, 1, int(key.mcc));
		sqlite3_bind_int  (s, 2, int(key.mnc));
		sqlite3_bind_int64(s, 3, sqlite3_int64(key.area));
		sqlite3_bind_int64(s, 4, sqlite3_int64(key.id));
		sqlite3_bind_text (s, 5, key.rat.string(), -1, SQLITE_TRANSIENT);
		if (sqlite3_step(s) != SQLITE_ROW)
			return false;
		t.pos     = { sqlite3_column_double(s, 0), sqlite3_column_double(s, 1) };
		t.range_m = sqlite3_column_type(s, 2) == SQLITE_NULL ? 1000.0 : sqlite3_column_double(s, 2);
		return true;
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
		    -1, &s, nullptr) == SQLITE_OK) {

			_cell_info.node().for_each_sub_node("cell", [&] (Node const &c) {
				Key const k = _key(c);
				if (n < MAX_CELLS && k.valid() && _lookup(s, k, t[n])) {
					t[n].weight = weight_of_dbm(_dbm(c));
					n++;
				}
			});
			if (n)
				credit = { _meta(db, "attribution_text"), _meta(db, "attribution_source"),
				           _meta(db, "attribution_license"), _meta(db, "attribution_changes") };
		}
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

	Main(Env &env) : _env(env)
	{
		_cell_info.sigh(_handler);
		_lookup_cells();
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	Libc::with_libc([&] { static Cell_location::Main main(env); });
}
