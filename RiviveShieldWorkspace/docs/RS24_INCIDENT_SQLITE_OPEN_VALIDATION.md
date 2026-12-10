# RS-24 Incident SQLite open validation — isolated test component

**Status: test-only implementation.** This does not approve `RS24_INCIDENT_SCHEMA_V1_REVIEW.sql` as a production schema. The available P3 header identifies itself as a review candidate (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:2-3`); its `IncidentRecord` declarations are at lines 580-588. The SQLite schema remains a review proposal, not a production contract.

## Component boundary

`IncidentSqliteOpenValidation` is built as `rs24_incident_sqlite_open_validation` and links the existing `rivive_sqlite` target. It does not vendor, fetch, or build another SQLite library.

- `OpenExisting` uses SQLite `READWRITE` without `CREATE`, requires an existing regular file, configures connection-local `foreign_keys=ON` and `synchronous=FULL`, and validates the expected `user_version`, version-marker row, exact schema-object definitions, WAL mode, `quick_check`, and `foreign_key_check` before returning a connection. Any mismatch fails closed; the validation path performs no application writes.
- The schema identity is an explicit `TestOnlySchemaIdentity` generated from the review SQL in an in-memory database. Its API and namespace are test-only so this unapproved schema cannot silently become a production identity rule.
- `InitializeNewForTesting` exclusively creates a new file (`CREATE_NEW` on Windows, `O_EXCL` on POSIX), then executes the review schema statement-by-statement. The schema's persistent DDL and `user_version=1` are enclosed by its `BEGIN IMMEDIATE`/`COMMIT`. Active transactions are rolled back on failure. Existing files are refused rather than initialized, overwritten, recovered, or migrated.
- SQLite connections and prepared statements are RAII-managed. A test failure point deliberately errors after the first persistent schema change; reopening verifies no schema object or version was committed.

## Isolated CTest coverage

Each CTest invocation creates and removes its own unique temporary directory and synthetic database/file. Tests cover new initialization/open/reopen, absent path non-creation, non-SQLite byte preservation, unsupported version preservation (including refusal by the test initializer), unexpected-schema preservation, corrupt SQLite byte preservation, and rollback after the injected initialization failure.

These tests do not implement or validate `SqliteIncidentRepository`, Incident record persistence/history snapshots, `claimDispatch`, identifier or timestamp derivation, migration, disk-capacity reservation, restart reconciliation, or W26. The expected schema identity and all new-database initialization remain explicitly test-only until schema and file-identity contracts are approved.

## Windows x64 commands

Run from `C:\dev\RS24IncidentSqliteOpenValidation\RiviveShieldWorkspace` in a Visual Studio Developer Command Prompt (or call `vcvars64.bat` first). These commands use the Visual Studio-bundled CMake/Ninja and the existing vcpkg checkout; SQLite is the repository's existing `rivive_sqlite` target.

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
set "PATH=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" -S . -B out/build/incident-open-validation-clean2 -G Ninja -DCMAKE_MAKE_PROGRAM="C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe" -DCMAKE_TOOLCHAIN_FILE=C:\dev\vcpkg\scripts\buildsystems\vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows -DVCPKG_INSTALLED_DIR=C:\dev\RS24IncidentSqliteOpenValidation\RiviveShieldWorkspace\out\vcpkg_installed -DCMAKE_C_COMPILER=cl.exe -DCMAKE_CXX_COMPILER=cl.exe -DBUILD_TESTING=ON
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build out/build/incident-open-validation-clean2 --clean-first --parallel 8
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe" --test-dir out/build/incident-open-validation-clean2 --output-on-failure
```
