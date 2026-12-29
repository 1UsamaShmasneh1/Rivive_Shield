// Optional RS-14 view linked to the RS-18 owner and the local SQLite adapter.
// Only the capture boundary and settings are test doubles. No network is opened.
#include "p3_draft.hpp"
#include <wx/wx.h>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>

wxIMPLEMENT_APP_NO_MAIN(wxApp);

namespace {
using namespace rivive::p3_draft;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

template<class T> T take(Result<T> result) {
    if (const auto* e = std::get_if<Error>(&result)) throw std::runtime_error(e->sanitizedMessage);
    return std::get<T>(std::move(result));
}

void check(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

struct Capture final : PacketCapture {
    std::promise<void> entered, resume;
    bool first = true;
    bool closed = false;
    Status open(const CaptureConfiguration&) override { return std::monostate{}; }
    Result<std::size_t> readBatch(std::size_t, const PacketSink&, Deadline end) override {
        if (first) {
            first = false;
            entered.set_value();
            if (resume.get_future().wait_until(end) != std::future_status::ready)
                return Error{ErrorCode::Expired, "UI did not respond during capture"};
        } else {
            std::this_thread::sleep_for(2ms);
        }
        return std::size_t{0};
    }
    Result<CaptureStatistics> statistics() const override { return CaptureStatistics{}; }
    void close() override { closed = true; }
};

struct Settings final : SettingsRepository {
    Result<TargetConfiguration> load() const override { return TargetConfiguration{}; }
    Status save(const TargetConfiguration&) override { return Error{ErrorCode::Unsupported, "Read only"}; }
};

void exercise(const fs::path& dir, const char* executable) {
    const auto file = (dir / "incident.sqlite").u8string();
    const TargetConfiguration target{"demo", fs::absolute(executable).u8string(), {"rs18_worker"},
                                     dir.u8string(), (dir / "booking.sqlite").u8string(), 18001};
    WindowsOwnedDemoProcess owned(target, "operator-test");
    const auto child = take(owned.start(SteadyTime::clock::now() + 3s));
    try {
        const auto live = take(owned.observe());
        check(live.state == ProcessState::Running, "Owned process did not start");
        const Now now = [] {
            return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
        };
        const PlanPolicy policy(target);
        DiagnosticAgent diagnosis(policy, now);
        DatabaseVerifier database;
        RecoveryVerifier verifier(owned, database, target, now);
        IncidentStateMachine machine;
        SqliteIncidentRepository store({file, 100ms, SqliteOpenMode::InitializeNew});
        RepairExecutor executor(owned, store, policy, now);
        IncidentOrchestrator core(store, diagnosis, executor, verifier, machine, now, 16);
        const CaptureConfiguration cfg{"test", 18001, 128, 512, 1, 1, 1s, 5s};
        Capture capture;
        Settings settings;
        WindowsConnectionObserver connections;
        TcpStreamDecoder tcp(cfg, {});
        HttpSessionTracker http(cfg, {}, now);
        Monitor monitor(capture, tcp, http, owned, connections, {}, now);
        WxDesktopView view;
        take(view.create());
        auto* frame = wxTheApp->GetTopWindow();
        check(frame != nullptr, "No operator window");
        ControllerRuntime runtime(monitor, core, owned, view, settings);
        DesktopPresenter presenter(view, core, runtime);
        const auto read = [frame](const char* key) {
            auto* control = wxWindow::FindWindowByName(key, frame);
            return control ? control->GetLabel() : wxString{};
        };
        const auto wait = [&](auto ready, const char* reason) {
            const auto end = SteadyTime::clock::now() + 3s;
            while (!ready()) {
                wxTheApp->ProcessPendingEvents();
                const auto state = take(core.view());
                if (state.visibleError) throw std::runtime_error(state.visibleError->sanitizedMessage);
                if (SteadyTime::clock::now() >= end) {
                    std::cerr << read("Alert").ToStdString() << " / " << read("State").ToStdString() << '\n';
                    throw std::runtime_error(reason);
                }
                std::this_thread::sleep_for(2ms);
            }
        };

        auto entered = capture.entered.get_future();
        take(runtime.startMonitoring(cfg));
        check(entered.wait_for(3s) == std::future_status::ready, "Capture did not start");
        // The worker is still blocked. Its notification must reach the actual wx controls.
        wait([&] { return read("Application").Contains("Running"); }, "UI blocked by capture");
        check(read("Application").Contains(std::to_string(child.processId)), "Wrong live PID");
        capture.resume.set_value();
        std::cout << "PASS wx callback while capture blocked, owned PID displayed\n";

        const auto observed = now();
        const HttpObservation response{{"127.0.0.1", 50100, "127.0.0.1", 18001}, 1, HttpMethod::Get,
            HttpOutcome::Completed, 503u, 1ms, observed, false, {}};
        const ControlEvent begin{ControlEventKind::BeginDiagnosis, {}, "test"};
        take(core.enqueue({"old-http", "EARLIER", 0, observed,
                           Evidence{"old", observed, EvidenceKind::Http, response}}));
        take(core.enqueue({"old-begin", "EARLIER", 1, now(), begin}));
        take(core.enqueue({"old-end", "EARLIER", 2, now(),
              DiagnosisResult{IncidentKind::HttpErrorResponse, {}, {"fixture", {}, {}, observed}, "no plan"}}));
        wait([&] { return read("State").Contains("Unresolved"); }, "Prior incident not closed");

        const auto at = now();
        const RepairPlan plan{"stop-plan", "CURRENT", 1, ActionId::ForceStopOwnedTarget, live.identity,
                              {"running", "response"}, at, at + 1min, "Fixture proposal"};
        auto current = response;
        current.observedAt = at;
        current.requestOrdinal = 2;
        take(core.enqueue({"new-http", "CURRENT", 0, at, Evidence{"response", at, EvidenceKind::Http, current}}));
        take(core.enqueue({"new-process", "CURRENT", 1, at,
                           Evidence{"running", live.observedAt, EvidenceKind::Process, live}}));
        take(core.enqueue({"new-begin", "CURRENT", 2, at, begin}));
        take(core.enqueue({"new-plan", "CURRENT", 3, at, DiagnosisResult{IncidentKind::HttpErrorResponse, plan,
                           {"fixture", "RS25-R2", plan.evidenceRefs, at}, "proposal"}}));
        wait([&] { return read("State").Contains("Awaiting approval"); }, "No proposal");
        take(presenter.requestHistory(0, 20));
        wait([&] { return read("History").Contains("EARLIER"); }, "Missing earlier incident");
        check(!read("History").Contains("CURRENT") && read("Application").Contains("Running") &&
              read("Application").Contains("Attribution unknown") && read("Activity").Contains("HTTP 503") &&
              read("State").Contains("CURRENT") && read("Evidence").Contains("HTTP 503") &&
              read("Evidence").Contains("Running") && read("Plan").Contains("stop-plan") &&
              read("Approval").Contains("No approval recorded"), "Incorrect operator regions");
        std::cout << "PASS application, unknown connection attribution, activity, evidence, plan and history\n";

        const auto invalid = presenter.submitDecision({"invalid", "CURRENT", 4, now(), begin});
        check(std::holds_alternative<Error>(invalid) && std::get<Error>(invalid).code == ErrorCode::InvalidArgument,
              "Presenter forwarded a control event as an approval");
        const auto decided = now();
        take(presenter.submitDecision({"operator", "CURRENT", 4, decided,
             Approval{"reject", "stop-plan", 1, "CURRENT", 4, ApprovalDecision::Reject, decided, "fixture"}}));
        wait([&] { return read("State").Contains("Declined"); }, "Missing rejection");
        check(read("Approval").Contains("Recorded rejection"), "Missing decision");
        std::cout << "PASS presenter rejected invalid input and displayed durable refusal\n";

        bool joined = false;
        frame->Bind(wxEVT_CLOSE_WINDOW, [&](wxCloseEvent& event) {
            const auto stopped = runtime.stopMonitoring(SteadyTime::clock::now() + 2s);
            joined = std::holds_alternative<std::monostate>(stopped);
            if (joined) event.Skip();
            else event.Veto();
        });
        check(frame->Close() && joined && capture.closed, "Window closed before worker shutdown");
        wxTheApp->ProcessPendingEvents();
        const auto after = take(owned.observe());
        check(after.state == ProcessState::Running && after.identity.processId == child.processId &&
              after.identity.creationToken == child.creationToken && !after.controllerRequestedStop,
              "Closing the controller affected its target");
        std::cout << "PASS close joined worker and left same owned process running\n";
    } catch (...) {
        (void)owned.forceStop(child, SteadyTime::clock::now() + 2s);
        throw;
    }
    take(owned.forceStop(child, SteadyTime::clock::now() + 2s)); // Test teardown only.
    SqliteIncidentRepository reopened({file, 100ms, SqliteOpenMode::OpenExisting});
    const auto saved = take(reopened.load("CURRENT"));
    check(take(reopened.loadPending()).empty() && saved.incident.status == IncidentStatus::Declined &&
          saved.incident.approvals.size() == 1 && saved.incident.approvals.front().decision == ApprovalDecision::Reject &&
          saved.attempts.empty() && saved.executions.empty(), "Reopened decision mismatch");
    std::cout << "PASS SQLite reopen, Declined, one refusal and zero attempts\n";
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "rs18_worker") {
        std::this_thread::sleep_for(20s);
        return 0;
    }
    if (argc != 1 || !wxEntryStart(argc, argv)) return 2;
    int result = 1;
    if (wxTheApp->CallOnInit()) {
        try {
            const auto dir = fs::temp_directory_path() /
                ("rs18-ui-" + std::to_string(SteadyTime::clock::now().time_since_epoch().count()));
            check(fs::create_directory(dir), "Temporary folder unavailable");
            exercise(dir, argv[0]);
            fs::remove(dir / "incident.sqlite");
            fs::remove(dir);
            result = 0;
        } catch (const std::exception& e) {
            std::cerr << e.what() << '\n';
        }
        wxTheApp->OnExit();
    }
    wxEntryCleanup();
    return result;
}
