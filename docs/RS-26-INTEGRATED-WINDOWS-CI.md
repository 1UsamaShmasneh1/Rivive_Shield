# RS-26 Windows booking CI review candidate

Base: Booking-only PR #12, `d407b663e3d0c29c5875726203964ed42719290b`.
This candidate carries the existing RS-26 Windows build and deployment gates
from `9705c5134da82a342e807524dd06913555df464e`, replacing the old
bootstrap-only probe on this branch with full CTest and the actual executable smoke.

Scope: Windows x64 Release build of both executables, Booking CTest, real loopback API
and temporary SQLite, including stop/relaunch of the test process. Restart here means
replacing a process against the same temporary database; it does not certify graceful
shutdown or hosted recovery. No workflow secrets, provisioning, real user data,
authorization channel, Oracle or hosted recovery, macOS, or GUI test.

Official previous bootstrap: [run 48146077384](https://github.com/1UsamaShmasneh1/Rivive_Shield/actions/runs/48146077384).
The integrated candidate needs its own hosted Actions run and Samy's review.
GitHub evidence remains Not Run until that result is available; localhost does not substitute for it.

## Windows x64 local results · 11 December 2026

- Native MSVC Release: both executables built.
- CTest: 18 passed, 0 failed (HTTP, real SQLite integration, and Booking repository cases).
- The workflow script then launched BookingBackend.exe against a new temporary SQLite database. GET 200, first POST 201, exact replay 200, overlap 409; after replacing the child process, GET and POST returned the original receipt and SQLite still held one row.

Run from the repository root in PowerShell with Git, Visual Studio x64 tools, and Python:

    ./scripts/rs26-windows-ci.ps1 -VcpkgRoot <matching-vcpkg-checkout> -BuildDirectory <fresh-build-directory> -PythonExecutable <python.exe>

The GitHub-hosted integrated job and Oracle tests have not run.

## Hosted dependency correction

The first integrated Actions job
[48731818506](https://github.com/1UsamaShmasneh1/Rivive_Shield/actions/runs/48731818506/job/149802713069)
failed while compiling the WinPcap Debug PDB (MSVC C1090/C2471), before building
the application or reaching tests. The Release CI script now passes a scoped
vcpkg overlay triplet that retains the stock x64 Windows dynamic linkage and
sets VCPKG_BUILD_TYPE=release. The pinned WinPcap MSBuild helper respects this
setting. No port or project dependency is removed; no workstation presets are
changed. Use a new build directory for this profile. The corrective hosted
build and tests must pass before claiming CI acceptance.
