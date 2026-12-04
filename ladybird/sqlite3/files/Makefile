#
# SQLite as shared library from the amalgamation. Goa provides CC, CPPFLAGS,
# and CFLAGS.
#
# The configuration: thread-safe (serialized), what the unix VFS can use of
# Genode's libc, and nothing that needs shared file mappings (mmap with
# MAP_SHARED), which Genode's file systems mostly lack:
#
# * no write-ahead log (its index is a shared mapping), 'PRAGMA
#   journal_mode=WAL' leaves the journal mode as it is (Ladybird's
#   LibDatabase accepts that, it reads back the mode applied)
# * no memory-mapped I/O
# * temporary tables and indices in memory (no /tmp needed)
# * no loadable extensions
#
SQLITE_DEFS := -DSQLITE_THREADSAFE=1 \
               -DSQLITE_OMIT_WAL \
               -DSQLITE_MAX_MMAP_SIZE=0 \
               -DSQLITE_TEMP_STORE=2 \
               -DSQLITE_OMIT_LOAD_EXTENSION \
               -DSQLITE_ENABLE_MATH_FUNCTIONS \
               -DSQLITE_DQS=0 \
               -DHAVE_USLEEP=1 -DHAVE_LOCALTIME_R=1 -DHAVE_GMTIME_R=1 \
               -DHAVE_FDATASYNC=1 -DHAVE_ISNAN=1

all: sqlite3.lib.so

sqlite3.o: sqlite3/sqlite3.c sqlite3/sqlite3.h
	$(CC) $(SQLITE_DEFS) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

sqlite3.lib.so: sqlite3.o
	$(CC) -shared -Wl,-soname=$@ $< -o $@
