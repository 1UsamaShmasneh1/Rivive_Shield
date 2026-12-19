# RS-24 W14/W21 isolated concurrent-save test

This test exercises `SqliteIncidentRepository::save`, `load`, and `history` from the external RS-18 source snapshot `4400e5326a83e3b66b9b7ded855a45afcfd210ca` against the pinned RS-24 checkout `179a695c8224a1a98281ea2c1f30c15b5f85b0a8`. The supplied archive SHA-256 is `EA87D982576489BC821596F533B4EE85351197DC0647A68A8E6D66CABE15DE38`.

The test uses fresh synthetic SQLite databases in the Windows temporary directory. Two worker processes load version 1 before a shared start gate, then each calls the real `save(candidate, 1)` once. Acceptance requires exactly one `SaveReceipt` and one `ErrorCode::Stale`; a third process reopens the store and checks the loaded record, immutable history, receipt timestamp, accepted events, and SQLite integrity. The standalone RS-18 baseline tests are separate from this W14/W21 test. This is isolated review evidence, not production schema approval or a claim of full repository, Booking, dispatch, or power-loss guarantees.

## Environment and commands

Run in an x64 Developer PowerShell with MSVC, CMake, and Ninja. Baseline environment used MSVC `19.52.37029.0`, CMake `4.3.1-msvc1`, and Ninja `1.13.2`. `vcvars64.bat` emitted `'vswhere.exe' is not recognized as an internal or external command`; the subsequent configure, build, and baseline CTest commands nevertheless returned exit code 0.

```powershell
$repo = 'C:\dev\RS24IncidentConcurrentInitialization'
$kit = 'C:\RS24W14Kit'
$build = 'C:\RS24W14Build'
$cases = Join-Path $repo 'RiviveShieldWorkspace\tests\rs24-save-cas'
$sqlite = Join-Path $repo 'RiviveShieldWorkspace\third_party\sqlite'

cmake -S $kit -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TRY_COMPILE_CONFIGURATION=Release "-DRS24_SQLITE_DIR=$sqlite"
cmake --build $build --parallel 4
ctest --test-dir $build --output-on-failure --no-tests=error

cmake -S $kit -B $build "-DRS24_CASES_DIR=$cases"
cmake --build $build --parallel 4
ctest --test-dir $build -N
ctest --test-dir $build -R '^RS24_W14_W21_concurrent_save_receipt$' -V --no-tests=error
ctest --test-dir $build -R '^RS24_W14_W21_concurrent_save_receipt$' -V --repeat until-fail:100 --no-tests=error --output-log 'C:\RS24W14Evidence\rounds.log'
ctest --test-dir $build --output-on-failure --no-tests=error --output-log 'C:\RS24W14Evidence\isolated.log'
```

The baseline CTest names are `rs18_sqlite_closure_reopen` and `rs18_sqlite_lost_final_receipt`. The W14/W21 target is added only when `RS24_CASES_DIR` points to this directory; the ordinary RS-24 CMake project does not discover it automatically.
