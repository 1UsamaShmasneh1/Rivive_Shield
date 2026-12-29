// Real Windows worker, monitor, coordinator, recovery dependencies and SQLite.
// Only the view, settings, input packets and observation sources are scripted.
#include "Fixture.h"
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {
namespace fs = std::filesystem;
struct Settings final : SettingsRepository {
    Result<TargetConfiguration> load() const override { return TargetConfiguration{}; }
    Status save(const TargetConfiguration&) override { return Error{ErrorCode::Unsupported,"read only"}; }
};
struct View final : DesktopView {
    std::mutex mutex;
    std::condition_variable available;
    std::deque<std::function<void()>> messages;
    std::vector<OperatorView> renders;
    std::optional<Error> failure;
    void render(const OperatorView& snapshot) override { renders.push_back(snapshot); }
    void showError(const Error& error) override { failure=error; }
    void postToUi(std::function<void()> work) override {
        std::lock_guard<std::mutex> lock(mutex);
        messages.push_back(std::move(work));
        available.notify_one();
    }
};
}

int main() try {
    const auto path=fs::temp_directory_path()/("rs11-runtime-"+std::to_string(
        SteadyTime::clock::now().time_since_epoch().count())+".db");
    check(!fs::exists(path),"runtime path collision");
    const auto cfg=limits();
    {
        SampleCapture capture;
        Wire a(capture,53120), b(capture,53121);
        a.open();
        for (const auto* reply:{&ok,&error500,&error500,&created}) {
            a.send(true,24,reply==&created ? post : get);
            a.send(false,24,*reply);
        }
        b.open(); b.send(true,24,get); b.send(false,24,ok.substr(0,ok.size()-1));
        b.send(false,20); b.send(true,20);
        Target target; Snapshots rows; Settings settings; View ui;
        SqliteIncidentRepository store({path.u8string(),2s,SqliteOpenMode::InitializeNew});
        PlanPolicy policy(TargetConfiguration{});
        DiagnosticAgent diagnosis(policy,utcNow);
        DatabaseVerifier database;
        RecoveryVerifier verifier(target,database,{},utcNow);
        RepairExecutor executor(target,store,policy,utcNow);
        IncidentStateMachine machine;
        IncidentOrchestrator core(store,diagnosis,executor,verifier,machine,utcNow,32);
        Monitor* bridge=nullptr;
        HttpSessionTracker http(cfg,[&](const HttpObservation& h){ bridge->receiveHttp(h); },utcNow);
        std::optional<Error> rejected;
        TcpStreamDecoder tcp(cfg,[&](const StreamChunk& c){
            const auto status=http.accept(c);
            if(const auto* e=std::get_if<Error>(&status)) rejected=*e;
        });
        std::vector<Evidence> delivered;
        std::vector<EvidenceId> admitted;
        IncidentId id;
        Monitor monitor(capture,tcp,http,target,rows,[&](const Evidence& e){
            // This fresh fixture has one producer and no approval or UI events.
            // Reserve successive expected revisions, including within one batch.
            delivered.push_back(e);
            const auto* h=std::get_if<HttpObservation>(&e.observation);
            if (id.empty()) {
                if (!h || h->captureUncertain || h->outcome!=HttpOutcome::Completed ||
                    !h->statusCode || *h->statusCode<500) return;
                id="incident-"+e.id;
            }
            const auto status=core.enqueue({"event-"+e.id,id,admitted.size(),utcNow(),e});
            if(const auto* error=std::get_if<Error>(&status)) rejected=*error;
            else admitted.push_back(e.id);
        },utcNow);
        bridge=&monitor;
        ControllerRuntime runtime(monitor,core,target,ui,settings);
        take(runtime.startMonitoring(cfg));
        const auto end=SteadyTime::clock::now()+7s;
        while(ui.renders.size()<5 && !ui.failure) {
            std::unique_lock<std::mutex> lock(ui.mutex);
            check(ui.available.wait_until(lock,end,[&]{return !ui.messages.empty();}),"no worker notification");
            auto callback=std::move(ui.messages.front());
            ui.messages.pop_front();
            lock.unlock();
            callback();
        }
        take(runtime.stopMonitoring(SteadyTime::clock::now()+2s));
        bridge=nullptr;
        check(!rejected && !ui.failure && ui.renders.size()==5 && !ui.renders.front().current,
              "worker delivery or durability");
        check(delivered.size()==6 && admitted.size()==4 && target.mutations==0,"observer delivery");
        for(std::size_t n=1;n<ui.renders.size();++n) {
            const auto& view=ui.renders[n];
            check(view.durable && view.current && view.process && view.process->state==ProcessState::Running &&
                  view.current->incident.id==id && view.current->incident.revision==n &&
                  view.current->incident.evidence.back().id==admitted[n-1] && view.recentActivity.size()==n,
                  "wrong revision, identity or owner");
        }
    }
    {
        SqliteIncidentRepository db({path.u8string(),2s,SqliteOpenMode::OpenExisting});
        const auto pending=take(db.loadPending());
        check(pending.size()==1 && take(db.history(0,20)).size()==4,"pending count");
        const auto& item=pending.front();
        check(item.incident.kind==IncidentKind::HttpErrorResponse && item.incident.status==IncidentStatus::Detected &&
              item.incident.plans.empty() && item.attempts.empty() && item.executions.empty(),"unexpected side effect");
        const auto& e=item.incident.evidence;
        check(e.size()==4 && std::get<HttpObservation>(e[2].observation).statusCode==201U &&
              std::get<HttpObservation>(e[3].observation).captureUncertain,"incomplete or POST lost");
    }
    for (const char* suffix:{"","-wal","-shm","-journal"}) {
        fs::path file=path;
        file+=suffix;
        if(!fs::exists(file)) continue;
        {
            std::ifstream input(file,std::ios::binary);
            check(input.is_open(),"readback");
            const std::string data(std::istreambuf_iterator<char>(input),{});
            for (const char* secret:{"GET_MARKER","POST_MARKER","BODY_MARKER","FAKE_MARKER","OOPS"})
                check(data.find(secret)==std::string::npos,"raw data retained");
        }
        fs::remove(file);
    }
    std::cout<<"PASS worker=1 observations=6 versions=4 ui=5 active=1 processMutations=0 rawMarkers=0\n";
    return 0;
} catch(const std::exception& e) { std::cerr<<"FAIL "<<e.what()<<'\n'; return 1; }
