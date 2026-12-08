# RS-24 · Windows x64 SQLite dependency smoke

**Evidence level:** isolated native dependency and proposed-schema smoke. It is not repository implementation, application linkage, or acceptance under W01–W26.

| Item | Observed |
|---|---|
| Build host | Windows x64; Visual Studio 2026 Developer PowerShell 18.10.3; MSVC tools 14.51.36260.0 |
| Source | Official SQLite 3.54.1 amalgamation; ZIP, `sqlite3.c`, and `sqlite3.h` hashes match the pin in [the design record](RS24_PRECODING_REVIEW_EN.md) |
| Linked runtime | `sqlite3_libversion_number() == 3054001`; 64-bit process; `SQLITE_SOURCE_ID` = `2026-10-16 14:45:20 555e07ef33f69a0957d24d8e555b702464a131d6f1607f4c3c1e4551e8e6ca76` |
| Proposed booking SQL | Exact Git blob `72e31a60d27ca4fcafdd90be39c06fec713249f2` from proposal revision `3766519` |
| Outcome | `RS24_NATIVE_X64_UPSTREAM_AND_PROPOSED_BOOKING_SQL_SMOKE_PASS` |

## Reproduction scope

Build the standalone harness with `cl /nologo /TC /Od /DSQLITE_THREADSAFE=1 /DSQLITE_OMIT_LOAD_EXTENSION sqlite3.c smoke.c /Fers24-sqlite-smoke.exe /link /MACHINE:X64`, then run `rs24-sqlite-smoke.exe booking_proposed.sql`. The isolation-only harness opened `:memory:` and reread `PRAGMA foreign_keys=1` before loading the SQL. It verified two application tables, `booking_intervals` as an index on `bookings`, a valid booking, rejection of a same-room overlap, acceptance of an adjacent interval, and rejection of an unknown room. No app configuration, on-disk database, repository class, or canonical schema file was changed.

This does not test the separate incident store, WAL/FULL behavior on disk, path aliases, process crashes, concurrent writers, application API behavior, or dispatch durability. **W01–W24 and W26 remain NOT RUN. W25 (macOS) remains NOT RUN, outside current Windows x64 scope.**
