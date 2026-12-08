# RS-24 · Ready-for-coding handoff for SQLite

**Status:** Pre-coding work only. No CMake, C/C++, dependencies, or application linkage have been changed.

## Verified baseline

At main revision `f11d614`, the workspace uses vcpkg for SQLite and `BookingBackend` directly links `unofficial::sqlite3::sqlite3`. The desktop target does not yet directly link SQLite. The root CMake project already uses C and C++; product C++ stays C++17. The [source pin](RS24_PRECODING_REVIEW_EN.md) and [isolated native smoke](RS24_WINDOWS_X64_DEPENDENCY_SMOKE.md) are verified, not integrated acceptance.

## Proposed first coding change

1. Add the official, checksum-verified SQLite 3.54.1 `sqlite3.c` and `sqlite3.h` once in a dedicated third-party directory. Keep upstream notices and the exact source identity. Do not hand-modify the amalgamation.
2. Define one project-owned static C dependency and expose its matching header. Link each executable through only the dependency path required by its reviewed repositories or verifier. Do not compile another amalgamation inside an executable or retain a second direct SQLite target.
3. Replace the current `BookingBackend` vcpkg SQLite link with that target. Remove the direct SQLite manifest dependency only after checking the Windows x64 dependency graph; any unavoidable transitive copy must not appear as a second SQLite provider in either executable. Do not change unrelated libraries or platform scope.
4. Configure from a clean Windows x64 build directory. Verify both executables build, verify SQLite version and `SQLITE_SOURCE_ID` in each SQLite consumer, and check linker inputs and executable dependencies for a competing SQLite .lib/.dll. Record build toolchain and exact executable/revision evidence.

**Owner handoff:** This is now the coding boundary. Stop before stage 1 until the owner gives the go-ahead. Subsequent repository work is limited to the approved P3-R2 API and continues with W01–W24 and W26 on Windows x64. All remain not run; W25 remains outside the current scope.
