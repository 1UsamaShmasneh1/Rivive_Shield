// Runs the actual Windows executable in an interactive desktop session.
// This checks the sample UI only. It never starts a service or a controller.
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    SetProcessDPIAware();
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(argv[1], nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                        &startup, &child)) {
        std::printf("FAIL launch, Win32 error %lu\n", GetLastError());
        return 1;
    }
    CloseHandle(child.hThread);
    std::pair<DWORD, HWND> target{child.dwProcessId, nullptr};
    for (int n = 0; n < 150 && !target.second; ++n) {
        if (WaitForSingleObject(child.hProcess, 50) != WAIT_TIMEOUT) break;
        EnumWindows([](HWND window, LPARAM data) -> BOOL {
            auto& match = *reinterpret_cast<decltype(target)*>(data);
            DWORD pid{};
            GetWindowThreadProcessId(window, &pid);
            if (pid != match.first || !IsWindowVisible(window)) return TRUE;
            wchar_t title[128]{};
            GetWindowTextW(window, title, 128);
            if (std::wstring(title) != L"Rivive Shield  |  Operator preview") return TRUE;
            match.second = window;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&target));
    }

    const HWND frame = target.second;
    const auto send = [](HWND window, UINT msg, WPARAM w = 0, LPARAM l = 0) {
        DWORD_PTR result{};
        return SendMessageTimeoutW(window, msg, w, l, SMTO_ABORTIFHUNG | SMTO_BLOCK,
                                   2000, &result) != 0;
    };
    int failures = 0;
    const auto expect = [&failures](bool ok, const char* label) {
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", label);
        if (!ok) ++failures;
    };
    expect(frame && send(frame, WM_NULL), "open and respond");
    if (frame) {
        std::vector<HWND> controls;
        EnumChildWindows(frame, [](HWND window, LPARAM data) -> BOOL {
            reinterpret_cast<std::vector<HWND>*>(data)->push_back(window);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&controls));
        const auto text = [&send](HWND control) {
            wchar_t buf[1024]{};
            if (!send(control, WM_GETTEXT, 1024, reinterpret_cast<LPARAM>(buf))) return std::wstring{};
            std::wstring value(buf);
            value.erase(std::remove(value.begin(), value.end(), L'\r'), value.end());
            std::replace(value.begin(), value.end(), L'\n', L' ');
            return value;
        };
        const auto button = [&](const wchar_t* caption) -> HWND {
            for (auto handle : controls) {
                wchar_t name[64]{};
                GetClassNameW(handle, name, 64);
                if (!_wcsicmp(name, L"Button") && text(handle) == caption) return handle;
            }
            return nullptr;
        };
        const auto locked = [&] {
            const HWND exact = button(L"Approve Start plan ST-047");
            const HWND approve = exact ? exact : button(L"Approve plan");
            const HWND decline = button(L"Decline");
            return approve && decline && !IsWindowEnabled(approve) && !IsWindowEnabled(decline);
        };
        const auto labels = [&] {
            std::wstring value;
            for (auto handle : controls) {
                wchar_t name[64]{};
                GetClassNameW(handle, name, 64);
                if (!_wcsicmp(name, L"Static") && IsWindowVisible(handle)) value += text(handle) + L"|";
            }
            return value;
        };
        const auto sample = [&](int index, std::initializer_list<const wchar_t*> required,
                                std::initializer_list<const wchar_t*> absent) {
            // wxID_HIGHEST (6000) + 140 is the first preview menu command.
            if (!send(frame, WM_COMMAND, MAKEWPARAM(6140 + index, 1)) ||
                !send(frame, WM_NULL) || !locked()) return false;
            const auto content = labels();
            const auto contains = [&](const wchar_t* fragment) {
                return content.find(fragment) != std::wstring::npos;
            };
            if (!contains(L"SAMPLE DATA") || !contains(L"OFFLINE") ||
                !std::all_of(required.begin(), required.end(), contains) ||
                std::any_of(absent.begin(), absent.end(), contains)) {
                std::printf("Unexpected labels: %ls\n", content.c_str());
                return false;
            }
            return true;
        };

        bool navigation = true;
        for (auto title : {L"Main Screen", L"Applications", L"Incidents", L"History", L"Settings", L"About"})
            navigation = navigation && button(title) && IsWindowEnabled(button(title));
        expect(navigation && !button(L"Loading") && !button(L"Start proposal"), "approved navigation separate from sample menu");
        const auto waitFor = [&](auto ready) {
            for (int n = 0; n < 80; ++n) {
                if (ready()) return true;
                Sleep(25);
            }
            return false;
        };
        const DWORD uiThread = GetWindowThreadProcessId(frame, nullptr);
        const auto details = [&](const wchar_t* title) {
            const auto control = button(title);
            if (!control || !PostMessageW(control, BM_CLICK, 0, 0)) return false;
            HWND dialog{};
            const bool opened = waitFor([&] {
                dialog = GetLastActivePopup(frame);
                return dialog && dialog != frame && IsWindowVisible(dialog)
                    && GetWindowThreadProcessId(dialog, nullptr) == uiThread;
            });
            if (!opened) return false;
            const auto caption = text(dialog);
            PostMessageW(dialog, WM_COMMAND, IDOK, 0);
            return waitFor([&] { return !IsWindow(dialog) && IsWindowEnabled(frame); })
                && caption.find(title) == 0 && caption.find(L"Sample data") != std::wstring::npos;
        };
        bool openedAll = true;
        for (auto title : {L"Applications", L"Incidents", L"History", L"Settings", L"About"}) {
            if (!details(title)) {
                std::printf("Failed to open/close %ls\n", title);
                openedAll = false;
                break;
            }
        }
        expect(openedAll && locked(), "read-only sidebar dialogs open and close");
        const auto menuOpen = [&] {
            GUITHREADINFO info{};
            info.cbSize = sizeof(info);
            return GetGUIThreadInfo(uiThread, &info) && (info.flags & GUI_POPUPMENUMODE);
        };
        const auto selector = button(L"DESIGN PREVIEW \u25be");
        const bool popup = selector && PostMessageW(selector, BM_CLICK, 0, 0) && waitFor(menuOpen);
        if (popup) PostMessageW(frame, WM_CANCELMODE, 0, 0);
        expect(popup && waitFor([&] { return !menuOpen(); }) && locked(), "design preview opens a sample menu");
        const auto first = labels();
        expect(first.find(L"Incident Panel") != std::wstring::npos &&
               first.find(L"Application Panel") != std::wstring::npos &&
               first.find(L"Activity Panel") != std::wstring::npos &&
               first.find(L"History Panel") != std::wstring::npos &&
               first.find(L"Final evidence") != std::wstring::npos, "UC-01 four panels and evidence column");
        expect(first.find(L"INC-0047") != std::wstring::npos && first.find(L"ST-047") != std::wstring::npos
               && first.find(L"INC-0045") != std::wstring::npos && first.find(L"INC-0046") != std::wstring::npos &&
               first.find(L"Verified + persisted") != std::wstring::npos && locked(), "initial incident and earlier history");
        expect(sample(1, {L"Loading incident history"}, {L"ST-047", L"INC-0045"}), "loading");
        expect(sample(2, {L"No current incident", L"No observations", L"No earlier incidents"},
                      {L"Loading", L"ST-047", L"INC-0047"}), "empty");
        expect(sample(3, {L"Inconclusive evidence", L"Attribution unknown", L"No proposal"},
                      {L"ST-047", L"All writers stopped"}), "inconclusive without plan");
        expect(sample(4, {L"STALE", L"ST-047", L"DIAGNOSING"}, {L"AWAITING APPROVAL"}),
               "stale proposal");
        expect(sample(5, {L"UNSAVED", L"History unavailable", L"NEEDS REVIEW"},
                      {L"INC-0045", L"ST-047"}), "unconfirmed save");
        expect(sample(0, {L"AWAITING APPROVAL", L"ST-047", L"No approval recorded",
                      L"No execution recorded", L"INC-0045"}, {L"STALE", L"UNSAVED"}), "start proposal");

        bool responsive = true;
        RECT initial{}, compact{}, restored{};
        GetWindowRect(frame, &initial);
        const int width = initial.right - initial.left;
        const int height = initial.bottom - initial.top;
        for (int n = 0; n < 6 && responsive; ++n) {
            const bool narrow = n % 2 == 0;
            responsive = SetWindowPos(frame, nullptr, 0, 0, narrow ? 710 : width,
                                      narrow ? 540 : height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)
                         && send(frame, WM_NULL);
            GetWindowRect(frame, narrow ? &compact : &restored);
            responsive = responsive && sample(narrow ? 3 : 0,
                {narrow ? L"Inconclusive evidence" : L"ST-047"}, {L"UNSAVED"});
        }
        expect(responsive && compact.right - compact.left < restored.right - restored.left &&
               restored.right - restored.left == width && restored.bottom - restored.top == height,
               "six resizes and sample changes, actions stay disabled");
        expect(sample(0, {L"AWAITING APPROVAL", L"ST-047"}, {L"STALE"}), "restored initial proposal");
        PostMessageW(frame, WM_CLOSE, 0, 0);
    }
    DWORD code{};
    expect(WaitForSingleObject(child.hProcess, 5000) == WAIT_OBJECT_0 &&
           GetExitCodeProcess(child.hProcess, &code) && code == 0, "normal close");
    CloseHandle(child.hProcess);
    return failures == 0 ? 0 : 1;
}
