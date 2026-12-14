#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "p3_draft.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>

using namespace rivive::p3_draft;
using namespace std::chrono_literals;

int main() {
    static_assert(sizeof(void*) == 8);
    unsigned passed = 0;
    unsigned failed = 0;
    const auto check = [&](const char* name, bool ok) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << '\n';
        ++(ok ? passed : failed);
        return ok;
    };
    const auto same = [](const ProcessIdentity& a, const ProcessIdentity& b) {
        return a.controllerSessionId == b.controllerSessionId && a.generation == b.generation &&
               a.processId == b.processId && a.creationToken == b.creationToken;
    };
    const auto rejected = [](const auto& result, ErrorCode expected) {
        const auto* error = std::get_if<Error>(&result);
        return error && error->code == expected;
    };
    const auto now = [] { return SteadyTime::clock::now(); };

    // Derive the only permitted child from this test binary, never argv, PATH or a PID.
    std::wstring module(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (!check("test executable located", length && length < module.size())) return 1;
    module.resize(length);
    const auto dir = std::filesystem::path(module).parent_path();
    const auto exe = dir / "rs15_child.exe";
    const auto flags = GetFileAttributesW(exe.c_str());
    if (!check("fixed sibling fixture", dir.is_absolute() && flags != INVALID_FILE_ATTRIBUTES &&
               !(flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))) return 1;

    WindowsOwnedDemoProcess owner({"RS15", exe.u8string(), {}, dir.u8string(), {}, 0}, "RS15-local");
    const auto initial = owner.observe();
    check("no child on construction", std::holds_alternative<ProcessObservation>(initial) &&
          std::get<ProcessObservation>(initial).state == ProcessState::NotStarted);
    check("expired launch rejected", rejected(owner.start(now()), ErrorCode::InvalidArgument));

    std::optional<ProcessIdentity> previous;
    for (Version generation : {1ULL, 2ULL}) {
        const auto started = owner.start(now() + 3s);
        const auto* id = std::get_if<ProcessIdentity>(&started);
        if (!check("owned child started", id != nullptr)) {
            std::cerr << std::get<Error>(started).sanitizedMessage << '\n';
            return 1;
        }
        check("complete session and lifetime", id->controllerSessionId == "RS15-local" &&
              id->generation == generation && id->processId && !id->creationToken.empty());
        const auto running = [&] {
            const auto read = owner.observe();
            const auto* p = std::get_if<ProcessObservation>(&read);
            return p && same(p->identity, *id) && p->state == ProcessState::Running &&
                   !p->exitCode && !p->controllerRequestedStop;
        };
        // The event's name independently matches PID and creation time from the child.
        const auto event = "Local\\Rivive.RS15." + std::to_string(id->processId) + "." + id->creationToken;
        HANDLE finish = nullptr;
        const auto readyBy = now() + 3s;
        while (now() < readyBy && running()) {
            finish = OpenEventA(EVENT_MODIFY_STATE, FALSE, event.c_str());
            if (finish) break;
            std::this_thread::sleep_for(5ms);
        }
        if (!check("child confirms own PID and creation time", finish != nullptr)) {
            const auto state = owner.observe();
            if (const auto* p = std::get_if<ProcessObservation>(&state); p && p->exitCode)
                std::cerr << "fixture exit code " << *p->exitCode << '\n';
            return 1;
        }
        check("duplicate launch blocked", rejected(owner.start(now() + 1s), ErrorCode::Conflict));
        check("expired stop rejected", rejected(owner.forceStop(*id, now()), ErrorCode::InvalidArgument));
        const auto stale = [&](const ProcessIdentity& wrong) {
            return rejected(owner.forceStop(wrong, now() + 1s), ErrorCode::Stale) && running();
        };
        auto wrong = *id;
        wrong.controllerSessionId += "-old";
        check("different session refused", stale(wrong));
        wrong = *id;
        ++wrong.generation;
        check("different generation refused", stale(wrong));
        wrong = *id;
        wrong.processId = 0;
        check("missing PID refused", stale(wrong));
        wrong = *id;
        wrong.creationToken += "-stale";
        check("same PID with mismatched creation token refused", stale(wrong));
        if (previous) {
            check("prior lifetime cannot address new child", !same(*previous, *id) && stale(*previous));
        }

        const auto waitForExit = [&](Deadline until) -> std::optional<ProcessObservation> {
            while (now() < until) {
                const auto read = owner.observe();
                const auto* p = std::get_if<ProcessObservation>(&read);
                if (!p || !same(p->identity, *id) || p->controllerRequestedStop) break;
                if (p->state == ProcessState::Exited) return *p;
                if (p->state != ProcessState::Running) break;
                std::this_thread::sleep_until((std::min)(until, now() + 5ms));
            }
            return std::nullopt;
        };
        const auto limit = now() + 50ms;
        const auto unfinished = waitForExit(limit);
        check("bounded wait expires without inventing exit", !unfinished && now() >= limit &&
              now() < limit + 1s && running());

        // Only a fixture signal. Neither a successful signal nor an exit code
        // substitutes for observation on the adapter's retained process handle.
        check("fixture released", SetEvent(finish) != FALSE);
        CloseHandle(finish);
        const auto exited = waitForExit(now() + 3s);
        if (!check("confirmed normal exit for same lifetime", exited && exited->exitCode == 37u)) return 1;
        const auto again = owner.observe();
        const auto* p = std::get_if<ProcessObservation>(&again);
        check("exit evidence stable until next launch", p && same(p->identity, *id) &&
              p->state == ProcessState::Exited && p->exitCode == 37u && !p->controllerRequestedStop);
        previous = *id;
    }
    std::cout << "Windows owned fixture: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
