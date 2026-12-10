# RS-24 Incident history snapshot integration tests

These isolated tests exercise the existing JSON Codec against the explicitly test-only Incident SQLite schema and initializer. They use unique temporary SQLite files and synthetic values only. They do not add a repository, change the Incident contract/schema, or establish production persistence behavior.

`RS24_incident_history_roundtrip` writes two canonical snapshots for one synthetic Incident. It uses prepared statements and separate transactions, advances the parent `record_version` before inserting version 2 as required by the review schema trigger, verifies each COMMIT, closes and reopens via `OpenExisting`, and checks ordered history identity/version/timestamps/bytes, Codec decode/encode bytes, nonalphabetical vector and nested evidence-reference order, and version-1 snapshot immutability.

`RS24_incident_history_corrupt_snapshot` stores malformed JSON as synthetic history data through a prepared statement without changing SQLite integrity or disabling schema triggers. After close/reopen, it confirms the row is readable, the Codec rejects it, and the snapshot plus parent identity/version remain unchanged.

## Windows x64 verification

Verified on Windows x64 with Visual Studio 2026 MSVC 19.52.37029.0, CMake 4.3.1-msvc1, Ninja 1.13.2, and the repository's bundled SQLite 3.54.1. A clean build succeeded. The two new tests passed **2/2** and the complete CTest suite passed **38/38**; **0 failures and 0 tests not run** in the final verification. `git diff --check` passed.

Run from `C:\dev\RS24IncidentHistoryRoundtrip\RiviveShieldWorkspace` in a Visual Studio x64 Developer Command Prompt:

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
cmake -S . -B out/build/incident-history-roundtrip-clean -G Ninja -DCMAKE_MAKE_PROGRAM="C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe" -DCMAKE_TOOLCHAIN_FILE=C:\dev\vcpkg\scripts\buildsystems\vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows -DVCPKG_INSTALLED_DIR=C:\dev\RS24IncidentSqliteOpenValidation\RiviveShieldWorkspace\out\vcpkg_installed -DCMAKE_C_COMPILER="C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.37025\bin\Hostx64\x64\cl.exe" -DCMAKE_CXX_COMPILER="C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.37025\bin\Hostx64\x64\cl.exe" -DBUILD_TESTING=ON
cmake --build out/build/incident-history-roundtrip-clean --clean-first --parallel 8
ctest --test-dir out/build/incident-history-roundtrip-clean -R "^RS24_incident_history_(roundtrip|corrupt_snapshot)$" --output-on-failure -V
ctest --test-dir out/build/incident-history-roundtrip-clean --output-on-failure
```

This test-only integration does not implement production Incident history persistence, dispatch, `claimDispatch`, migrations, or W26. Process-level tests do not establish power-loss durability or full application acceptance.
