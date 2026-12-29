// Synthetic wire tests for the integrated owner. No Npcap or real target.
#include "../Monitor/tests/Fixture.h"
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {
struct Fixed final : SettingsRepository {
    Result<TargetConfiguration> load() const override {
        return TargetConfiguration{"synthetic", "no-program", {}, "", "booking.sqlite", 18123};
    }
    Status save(const TargetConfiguration&) override { return Error{ErrorCode::Unsupported,"fixed"}; }
};
struct Sink final : DesktopView {
    void postToUi(std::function<void()> work) override { work(); }
    void render(const OperatorView&) override {}
    void showError(const Error&) override { failed = true; }
    std::atomic<bool> failed{false};
};
}

int main(int argc, char** argv) try {
    namespace fs = std::filesystem;
    check(argc == 3, "mode and bundle required");
    const std::string mode = argv[1];
    const auto path = fs::temp_directory_path() / ("rs20-test-" + mode + "-" +
        std::to_string(SteadyTime::clock::now().time_since_epoch().count()) + ".sqlite");
    auto cfg = limits();
    cfg.maxBufferedBytes = 1024 * 1024;
    const bool page = mode == "bundle" || mode == "budget";
    {
        SampleCapture packets;
        Wire client(packets, 51777);
        client.open();
        if (page) {
            std::ifstream js(argv[2], std::ios::binary);
            const std::string body(std::istreambuf_iterator<char>(js), {});
            check(body.size() > 40960 && body.size() < 512 * 1024, "unexpected bundle size");
            const auto response = "HTTP/1.1 200 OK\r\nContent-Length: " +
                std::to_string(body.size()) + "\r\n\r\n" + body;
            const int total = mode == "budget" ? 5 : 1;
            for (int n = 0; n < total; ++n) {
                client.send(true,24,get);
                for (std::size_t j=0; j < response.size(); j+=8192)
                    client.send(false,24,response.substr(j,8192));
            }
        } else {
            const int n = mode == "single" ? 1 : 2;
            for (int j=0; j<n; ++j) { client.send(true,24,get); client.send(false,24,error500); }
        }
        Fixed fixed;
        Target target;
        Snapshots rows;
        rows.fault = 1;
        Sink view;
        SqliteIncidentRepository store({path.u8string(), 1s, SqliteOpenMode::InitializeNew});
        PlanPolicy policy(take(fixed.load()));
        DiagnosticAgent agent(policy,utcNow);
        DatabaseVerifier db;
        RecoveryVerifier verifier(target,db,take(fixed.load()),utcNow);
        RepairExecutor executor(target,store,policy,utcNow);
        IncidentStateMachine machine;
        IncidentOrchestrator core(store,agent,executor,verifier,machine,utcNow,128);
        Monitor* bridge=nullptr;
        HttpSessionTracker http(cfg,[&](const HttpObservation& h){bridge->receiveHttp(h);},utcNow);
        TcpStreamDecoder tcp(cfg,[&](const StreamChunk& c){(void)http.accept(c);});
        std::atomic<int> complete{0};
        Version ordinal = 0;
        Monitor monitor(packets,tcp,http,target,rows,[&](const Evidence& e) {
            const auto* h=std::get_if<HttpObservation>(&e.observation);
            if (!h || h->captureUncertain || h->outcome != HttpOutcome::Completed) return;
            if (h->statusCode == 200u) ++complete;
            if (h->statusCode == 500u)
                take(core.enqueue({"obs-"+e.id, "test", ordinal++, utcNow(), e}));
        },utcNow);
        bridge=&monitor;
        ControllerRuntime runtime(monitor,core,target,view,fixed);
        take(runtime.startMonitoring(cfg));
        const auto end=SteadyTime::clock::now()+5s;
        while (SteadyTime::clock::now() < end && !view.failed) {
            const auto v = take(core.view());
            if ((mode=="bundle" && complete==1) ||
                (v.current && v.current->incident.status==IncidentStatus::Unresolved)) break;
            std::this_thread::sleep_for(5ms);
        }
        take(runtime.stopMonitoring(SteadyTime::clock::now()+2s));
        bridge=nullptr;
        check(!target.mutations && (view.failed == (mode=="budget")), "unexpected effect or monitor result");
        const auto v = take(core.view());
        if (page) {
            check(!v.current && complete == (mode=="budget"?4:1), "bundle observation count");
            std::cout<<"Completed "<<complete<<", accepted frame input "<<packets.total<<" bytes\n";
        } else {
            check(v.durable && v.current && v.current->incident.status==IncidentStatus::Unresolved &&
                v.current->incident.evidence.size()==(mode=="single"?2u:3u) &&
                v.current->incident.ruleAudits.size()==1 && v.current->incident.plans.empty() &&
                v.current->incident.approvals.empty() && v.current->attempts.empty(), "unsafe uncorroborated plan");
        }
    }
    {
        SqliteIncidentRepository db({path.u8string(),1s,SqliteOpenMode::OpenExisting});
        check(take(db.loadPending()).empty(),"pending after reopen");
        const auto history=take(db.history(0,20));
        check(history.size()==(page?0u:(mode=="single"?4u:5u)),"history mismatch");
    }
    fs::remove(path);
    std::cout<<"PASS "<<mode<<" mutations=0\n";
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
