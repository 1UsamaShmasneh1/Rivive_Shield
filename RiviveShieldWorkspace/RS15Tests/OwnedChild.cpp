#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <iomanip>
#include <sstream>

// No arguments, subprocesses or files. Publish readiness using this lifetime's
// own OS identity. Always exit independently, including if the parent fails.
int main() {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 10;
    ULARGE_INTEGER ticks{};
    ticks.LowPart = created.dwLowDateTime;
    ticks.HighPart = created.dwHighDateTime;
    std::ostringstream name;
    name << "Local\\Rivive.RS15." << GetCurrentProcessId() << ".win-ct-"
         << std::setfill('0') << std::hex << std::setw(16) << ticks.QuadPart;
    HANDLE finish = CreateEventA(nullptr, TRUE, FALSE, name.str().c_str());
    if (!finish) return 11;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(finish);
        return 12;
    }
    const DWORD result = WaitForSingleObject(finish, 8000);
    CloseHandle(finish);
    return result == WAIT_OBJECT_0 ? 37 : 13;
}
