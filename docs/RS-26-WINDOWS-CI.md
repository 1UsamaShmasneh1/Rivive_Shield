# RS-26: Windows x64 CI, phase 1

The Windows job builds both C++17 executables using MSVC x64, Ninja and the
vcpkg baseline already pinned in the workspace manifest. The runtime smoke
executes the current BookingBackend scaffold and verifies its SQLite and
cpp-httplib initialization. It times out after 12 seconds. No network listener
or production data is needed. The wxWidgets binary is built but not launched
by the headless job; interactive GUI acceptance remains separate.

This does not establish booking/recovery integration, RS-22/RS-23 completion
or hosting on Oracle. No cloud resources, deployment workflow or credential
is introduced. When the backend scaffold becomes a real long-lived server,
replace this bootstrap smoke with its reviewed, isolated startup/health test.
