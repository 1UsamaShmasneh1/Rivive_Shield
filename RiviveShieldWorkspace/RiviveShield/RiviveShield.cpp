#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <iostream>
#include <wx/wx.h>
#include "p3_draft.hpp"
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <future>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
namespace rivive::p3_draft {
LocalSettingsRepository::LocalSettingsRepository(std::string path) : path_(std::move(path)) {}

Result<TargetConfiguration> LocalSettingsRepository::load() const try {
    const auto dir = fs::u8path(path_);
    const auto db = dir / "booking.sqlite";
    const auto descriptor = dir / "port.txt";
    const Error invalid{ErrorCode::InvalidArgument, "Expected booking.sqlite and a decimal port.txt in a local folder."};
    if (!dir.is_absolute() || !fs::is_regular_file(db) || !fs::is_regular_file(descriptor) ||
        fs::file_size(descriptor) > 8 || fs::hard_link_count(db) != 1 || fs::canonical(db) != db)
        return invalid;
    std::ifstream input(descriptor);
    unsigned port = 0;
    if (!(input >> port) || port < 1024 || port > 65535 || !(input >> std::ws).eof()) return invalid;
    wchar_t file[32768]{};
    const auto size = GetModuleFileNameW(nullptr, file, 32768);
    if (!size || size >= 32768) return invalid;
    const auto program = fs::canonical(fs::path(file).parent_path() / "BookingBackend.exe");
    if (!fs::is_regular_file(program)) return invalid;
    return TargetConfiguration{"Study-room booking", program.u8string(), {db.u8string(), std::to_string(port)},
        dir.u8string(), db.u8string(), static_cast<std::uint16_t>(port)};
} catch (...) {
    return Error{ErrorCode::StorageUnavailable, "Cannot validate the local booking configuration."};
}
Status LocalSettingsRepository::save(const TargetConfiguration&) {
    return Error{ErrorCode::Unsupported, "This session uses a fixed configuration."};
}
} // namespace rivive::p3_draft

wxIMPLEMENT_APP_NO_MAIN(wxApp);

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command, int show) {
    using namespace rivive::p3_draft;
    using S = IncidentStatus;
    if (!wxEntryStart(instance, previous, command, show)) return 1;
    int result = 1;
    try {
        if (!wxTheApp->CallOnInit())
            throw std::runtime_error("Run RiviveShield.exe without arguments in the target folder.");
        const auto take = [](auto value) {
            if (const auto* e = std::get_if<Error>(&value)) throw std::runtime_error(e->sanitizedMessage);
            return std::get<0>(std::move(value));
        };
        const auto now = [] { return std::chrono::time_point_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now()); };
        WSADATA winsock{};
        if (WSAStartup(MAKEWORD(2, 2), &winsock)) throw std::runtime_error("Local sockets unavailable.");
        const auto release = [](WSADATA*) { WSACleanup(); };
        const std::unique_ptr<WSADATA, decltype(release)> cleanup(&winsock, release);
        const auto dir = fs::canonical(fs::current_path());
        LocalSettingsRepository settings(dir.u8string());
        const auto config = take(settings.load());
        std::unique_ptr<void, decltype(&CloseHandle)> controllerLock(
            CreateFileW((dir / L"controller.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr), CloseHandle);
        if (controllerLock.get() == INVALID_HANDLE_VALUE) {
            (void)controllerLock.release();
            throw std::runtime_error("Another controller is active or the target folder is unavailable.");
        }
        const auto ledger = dir / "incidents.sqlite";
        if (fs::exists(ledger) && (fs::canonical(ledger) != ledger || fs::hard_link_count(ledger) != 1 ||
            fs::equivalent(ledger, fs::u8path(config.bookingDatabasePath))))
            throw std::runtime_error("Separate, unaliased incident and booking files are required.");
        const CaptureConfiguration captureConfig{R"(\Device\NPF_Loopback)", config.loopbackPort,
            65539, 1024 * 1024, 16, 8, 5s, 2s};
        WxDesktopView view;
        take(view.create());
        auto* frame = wxTheApp->GetTopWindow();
        auto* setup = frame->FindWindow("Setup");
        auto* approve = frame->FindWindow("Approve");
        auto* decline = frame->FindWindow("Decline");
        setup->Disable();
        SqliteIncidentRepository store({ledger.u8string(), 1s,
            fs::exists(ledger) ? SqliteOpenMode::OpenExisting : SqliteOpenMode::InitializeNew});
        const auto session = "rs20-" + std::to_string(GetCurrentProcessId()) + "-" +
            std::to_string(now().time_since_epoch().count());
        WindowsOwnedDemoProcess process(config, session);
        WindowsConnectionObserver connections;
        PlanPolicy policy(config);
        DiagnosticAgent diagnosis(policy, now);
        DatabaseVerifier database;
        RepairExecutor executor(process, store, policy, now);
        RecoveryVerifier verifier(process, database, config, now);
        IncidentStateMachine machine;
        IncidentOrchestrator core(store, diagnosis, executor, verifier, machine, now, 128);

        // This operator request is deliberately outside the passive observer.
        // Its TCP connection remains open for both independent owner checks.
        std::atomic<int> probePort{0};
        std::future<void> request;
        std::atomic<bool> closing{false};
        Monitor* bridge = nullptr;
        HttpSessionTracker http(captureConfig, [&](const HttpObservation& h) {
            if (bridge) bridge->receiveHttp(h);
        }, now);
        TcpStreamDecoder tcp(captureConfig, [&](const StreamChunk& chunk) {
            const auto status = http.accept(chunk);
            if (const auto* error = std::get_if<Error>(&status);
                error && error->code == ErrorCode::InternalError) throw std::runtime_error("HTTP tracking failed");
        });
        PcapLoopbackCapture capture;
        IncidentId active;
        Version reserved = 0;
        unsigned long long sequence = 0;
        std::optional<ProcessObservation> lastProcess;
        std::vector<HttpObservation> activity;
        Monitor monitor(capture, tcp, http, process, connections, [&](const Evidence& evidence) {
            if (closing) return;
            const auto* h = std::get_if<HttpObservation>(&evidence.observation);
            const auto* p = std::get_if<ProcessObservation>(&evidence.observation);
            if (p) lastProcess = *p;
            const auto state = take(core.view());
            if (!state.durable) return;
            const auto* current = state.current ? &*state.current : nullptr;
            if (current) {
                const auto& i = current->incident;
                if (i.status == S::Recovered || i.status == S::Declined || i.status == S::Unresolved) {
                    if (active == i.id) active.clear();
                    current = nullptr;
                } else {
                    if (active != i.id) { active = i.id; reserved = 0; }
                    reserved = std::max(reserved, i.revision);
                }
            }
            if (active.empty()) {
                const bool fault = h && h->outcome == HttpOutcome::Completed && !h->captureUncertain &&
                    h->statusCode && *h->statusCode >= 500 && *h->statusCode <= 599 &&
                    (h->method == HttpMethod::Get || h->method == HttpMethod::Post);
                const bool exit = p && p->state == ProcessState::Exited && !p->controllerRequestedStop &&
                    p->identity.controllerSessionId == session;
                if (!fault && !exit) {
                    if (h) {
                        activity.push_back(*h);
                        if (activity.size() > 3) activity.erase(activity.begin());
                    }
                    if (p || h) {
                        auto live = state;
                        live.recentActivity = activity;
                        live.process = lastProcess;
                        view.postToUi([&view, live = std::move(live)] { view.render(live); });
                    }
                    return;
                }
                active = session + "-" + std::to_string(++sequence);
                reserved = 0;
            }
            // An arbitrary GET (including a static file) cannot prove recovery.
            // Only the exact port of the operator's validated rooms response qualifies.
            if (current && current->incident.status == S::Verifying && h && probePort != 0 &&
                h->method == HttpMethod::Get && !current->attempts.empty() && !current->executions.empty()) {
                const auto until = SteadyTime::clock::now() + 250ms;
                while (probePort == -1 && !closing && SteadyTime::clock::now() < until)
                    std::this_thread::sleep_for(1ms);
                if (probePort == h->flow.clientPort && h->flow.clientPort && h->requestOrdinal == 1) {
                    probePort = 0;
                    const auto& i = current->incident;
                    const auto db = std::find_if(i.evidence.rbegin(), i.evidence.rend(),
                        [](const auto& e) { return e.kind == EvidenceKind::Database; });
                    if (db != i.evidence.rend() && !i.plans.empty()) {
                        const auto batch = take(verifier.verify(i.plans.back(), current->attempts.back(),
                            current->executions.back(), std::get<DatabaseCheck>(db->observation),
                            {evidence}, SteadyTime::clock::now() + 2s));
                        take(core.enqueue({"verify-" + evidence.id, active, reserved, now(), batch}));
                        ++reserved;
                        return;
                    }
                }
            }
            take(core.enqueue({"obs-" + evidence.id, active, reserved, now(), evidence}));
            ++reserved;
        }, now);
        bridge = &monitor;
        ControllerRuntime runtime(monitor, core, process, view, settings);
        DesktopPresenter presenter(view, core, runtime);
        const auto confirm = [&](const std::wstring& title, const std::wstring& details) {
            return MessageBoxW(static_cast<HWND>(frame->GetHandle()), details.c_str(), title.c_str(),
                MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES;
        };
        const auto report = [&](const Status& status) {
            if (const auto* e = std::get_if<Error>(&status)) view.showError(*e);
        };
        const auto target = fs::u8path(config.executablePath).wstring() + L"\n" +
            fs::u8path(config.bookingDatabasePath).wstring() + L"\nhttp://127.0.0.1:" +
            std::to_wstring(config.loopbackPort) + L"/";
        setup->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
            if (confirm(L"Start booking", L"Start this independent application?\n\n" + target)) {
                // A surviving standalone backend is never adopted or stopped.
                sockaddr_in endpoint{};
                endpoint.sin_family = AF_INET;
                endpoint.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                endpoint.sin_port = htons(config.loopbackPort);
                const auto probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                const bool available = probe != INVALID_SOCKET &&
                    ::bind(probe, reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint)) == 0;
                if (probe != INVALID_SOCKET) closesocket(probe);
                if (!available) {
                    report(Error{ErrorCode::Busy, "Loopback port unavailable. Existing applications were left running."});
                    return;
                }
                setup->Disable();
                report(runtime.requestInitialStart());
            }
        });
        const auto decide = [&](bool yes) {
            const auto snapshot = std::get<OperatorView>(core.view());
            if (!snapshot.current || !snapshot.durable || closing) return;
            const auto& i = snapshot.current->incident;
            if (i.status == S::Verifying && yes) {
                if (approve->GetLabel() != "Check rooms" ||
                    (request.valid() && request.wait_for(0ms) != std::future_status::ready)) return;
                probePort = -1;
                request = std::async(std::launch::async, [&] {
                    try {
                        httplib::Client read("127.0.0.1", config.loopbackPort);
                        read.set_connection_timeout(1s);
                        read.set_read_timeout(2s);
                        read.set_write_timeout(1s);
                        read.set_keep_alive(true);
                        const auto response = read.Get("/api/rooms");
                        sockaddr_in address{};
                        int length = sizeof(address);
                        if (response && response->status == 200 && response->body.size() <= 1024 * 1024 &&
                            !getsockname(read.socket(), reinterpret_cast<sockaddr*>(&address), &length)) {
                            const auto body = nlohmann::json::parse(response->body);
                            if (body.is_object() && body.contains("rooms") && body.at("rooms").is_array()) {
                                probePort = ntohs(address.sin_port);
                                const auto end = SteadyTime::clock::now() + 3s;
                                while (!closing && SteadyTime::clock::now() < end) {
                                    const auto v = std::get<OperatorView>(core.view());
                                    if (!v.current || v.current->incident.status != S::Verifying) break;
                                    std::this_thread::sleep_for(15ms);
                                }
                            }
                        }
                    } catch (...) { /* No usable independent evidence. */ }
                    probePort = 0;
                });
                return;
            }
            if (snapshot.repairsBlocked || i.status != S::AwaitingApproval || i.plans.empty() ||
                approve->GetToolTipText() != wxString::FromUTF8(i.id + "/" + std::to_string(i.revision))) return;
            const auto& plan = i.plans.back();
            const auto& owner = plan.expectedProcess;
            if (owner.controllerSessionId != session) return;
            if (now() >= plan.expiresAt) {
                view.render(snapshot);
                return;
            }
            const auto action = plan.action == ActionId::ForceStopOwnedTarget ? L"Force-stop" : L"Start";
            const auto question = std::wstring(yes ? L"Approve " : L"Decline ") + action;
            const auto wide = [](const std::string& s) { return wxString::FromUTF8(s).ToStdWstring(); };
            std::wstring details = question + L" for this plan only?\n\n" + target + L"\nPID " +
                std::to_wstring(owner.processId) + L"   Generation " + std::to_wstring(owner.generation) +
                L"\nProcess token " + wide(owner.creationToken) + L"\nIncident " + wide(i.id) + L" / " +
                std::to_wstring(i.revision) + L"\nPlan " + wide(plan.id) + L" / " + std::to_wstring(plan.revision) +
                L"\n" + wide(plan.explanation) + L"\nEvidence";
            for (const auto& ref : plan.evidenceRefs) details += L"\n" + wide(ref);
            if (!confirm(question, details) || closing) return;
            const auto fresh = std::get<OperatorView>(core.view());
            if (!fresh.durable || !fresh.current || fresh.repairsBlocked || fresh.current->incident.id != i.id ||
                fresh.current->incident.revision != i.revision ||
                fresh.current->incident.status != S::AwaitingApproval ||
                fresh.current->incident.plans.empty() ||
                fresh.current->incident.plans.back().id != plan.id ||
                fresh.current->incident.plans.back().revision != plan.revision ||
                now() >= plan.expiresAt || now() >= fresh.current->incident.plans.back().expiresAt) {
                // The dialog may have outlived its proposal. Preserve the current
                // authoritative state rather than reporting a storage failure.
                view.render(fresh);
                return;
            }
            approve->Disable();
            decline->Disable();
            const auto at = now();
            const Approval answer{"op-" + plan.id, plan.id, plan.revision, i.id, i.revision,
                yes ? ApprovalDecision::Approve : ApprovalDecision::Reject, at, "local operator"};
            report(presenter.submitDecision({"decision-" + plan.id, i.id, i.revision, at, answer}));
        };
        approve->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { decide(true); });
        decline->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { decide(false); });
        // A quiet connection may produce no new events before a plan expires.
        // This timer only updates presentation. The owner still validates every decision.
        wxTimer expiry(frame);
        frame->Bind(wxEVT_TIMER, [&](wxTimerEvent&) {
            if (closing || !decline->IsEnabled()) return;
            const auto snapshot = std::get<OperatorView>(core.view());
            if (snapshot.current && snapshot.current->incident.status == S::AwaitingApproval &&
                !snapshot.current->incident.plans.empty() &&
                now() >= snapshot.current->incident.plans.back().expiresAt)
                view.render(snapshot);
        }, expiry.GetId());
        expiry.Start(200);
        frame->Bind(wxEVT_CLOSE_WINDOW, [&](wxCloseEvent& event) {
            closing = true;
            expiry.Stop();
            const auto ended = runtime.stopMonitoring(SteadyTime::clock::now() + 5s);
            if (std::holds_alternative<Error>(ended) && event.CanVeto()) {
                event.Veto();
                frame->SetLabel("Finishing local checks. Close again to exit.");
                return;
            }
            if (request.valid()) request.wait();
            bridge = nullptr;
            event.Skip();
        });
        take(runtime.startMonitoring(captureConfig));
        (void)presenter.requestHistory(0, 20);
        view.show();
        result = wxTheApp->OnRun();
        closing = true;
        take(runtime.stopMonitoring(SteadyTime::clock::now() + 5s));
        if (request.valid()) request.wait();
        bridge = nullptr;
        wxTheApp->OnExit();
    } catch (const std::exception& e) {
        std::cerr << "RS20 setup: " << e.what() << std::endl;
        MessageBoxA(nullptr, e.what(), "Rivive Shield setup", MB_OK | MB_ICONERROR);
    }
    wxEntryCleanup();
    return result;
}
