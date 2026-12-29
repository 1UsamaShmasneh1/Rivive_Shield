#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include "Fixture.h"
#include "IncidentJsonCodecInternal.h"
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {
namespace fs = std::filesystem;
namespace codec = rivive::rs24::incident_codec_detail;
void signal(const fs::path& path, unsigned number = 1) {
    const fs::path staging = path.wstring()+L".new";
    std::ofstream out(staging);
    out << number << '\n';
    out.close();
    check(out.good(), "fixture signal failed");
    fs::rename(staging,path);
}
void awaitFile(const fs::path& path) {
    const auto until=SteadyTime::clock::now()+12s;
    while (!fs::exists(path)) {
        check(SteadyTime::clock::now()<until,"fixture handshake expired");
        Sleep(5);
    }
}

// Separate synthetic application, no monitor calls. Both peers belong to this
// test process and the OS selects its private IPv4 loopback service port.
int child(bool quiet, bool selfCheck) {
    if (quiet) {
        signal("port",18123);
        awaitFile("go");
        return 7;
    }
    WSADATA data{};
    check(WSAStartup(MAKEWORD(2,2),&data)==0,"WSAStartup");
    const auto listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    sockaddr_in endpoint{};
    endpoint.sin_family=AF_INET;
    endpoint.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    int length=sizeof(endpoint);
    check(listener!=INVALID_SOCKET &&
          bind(listener,reinterpret_cast<sockaddr*>(&endpoint),length)==0 &&
          listen(listener,1)==0 && getsockname(listener,reinterpret_cast<sockaddr*>(&endpoint),&length)==0,
          "private listener");
    if (!selfCheck) {
        signal("port",ntohs(endpoint.sin_port));
        awaitFile("go");
    }
    const auto transfer=[](SOCKET writer, SOCKET reader, const std::string& bytes) {
        const int n=static_cast<int>(bytes.size());
        std::string copy(bytes.size(),'\0');
        check(send(writer,bytes.data(),n,0)==n && recv(reader,copy.data(),n,MSG_WAITALL)==n && copy==bytes,
              "test transfer");
    };
    for (int n=0;n<4;++n) {
        const auto client=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        check(client!=INVALID_SOCKET && connect(client,reinterpret_cast<sockaddr*>(&endpoint),length)==0,
              "private client connection");
        const auto server=accept(listener,nullptr,nullptr);
        check(server!=INVALID_SOCKET,"private server connection");
        const DWORD timeout=3000;
        for (SOCKET peer : {server,client}) {
            check(setsockopt(peer,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout))==0,
                  "read timeout");
        }
        if (n==0) {
            transfer(client,server,post.substr(0,27)); Sleep(50);
            transfer(client,server,post.substr(27)); transfer(server,client,created);
            Sleep(120);
            transfer(client,server,get); transfer(server,client,ok.substr(0,ok.size()-1));
            Sleep(150); transfer(server,client,"}");
        } else if (n==1) {
            transfer(client,server,get+get); transfer(server,client,ok+ok);
        } else if (n==2) {
            transfer(client,server,get); Sleep(2300);
        } else {
            for (int repeat=0; repeat<2; ++repeat) {
                transfer(client,server,get); transfer(server,client,error500); Sleep(120);
            }
        }
        Sleep(180);
        closesocket(server); closesocket(client);
    }
    closesocket(listener); WSACleanup();
    // Give the owner time to drain the filtered session before a natural exit.
    Sleep(250);
    return selfCheck ? 0 : 7;
}

void inspect(const fs::path& dir) {
    for(const auto& f:fs::directory_iterator(dir)) {
        std::ifstream file(f.path(),std::ios::binary);
        check(file.is_open(),"cannot inspect fixture");
        std::string bytes(std::istreambuf_iterator<char>(file),{});
        for (const char* marker:{"GET_MARKER","POST_MARKER","BODY_MARKER","FAKE_MARKER","OOPS"})
            check(bytes.find(marker)==std::string::npos,"application content persisted");
    }
}

void integration(const std::string& mode, const fs::path& exe) {
    const bool live=mode=="live", quiet=mode=="exit", replay=mode=="replay";
    check(live || quiet || replay,"unknown mode");
    const auto dir=fs::temp_directory_path()/("rs11-"+std::to_string(GetCurrentProcessId())+"-"+
        std::to_string(SteadyTime::clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir),"test directory collision");
    const auto db=(dir/"incidents.db").u8string();
    unsigned port=18123;
    TargetConfiguration settings{"RS11 fixture",exe.u8string(),{quiet ? "quiet-child" : "http-child"},
        dir.u8string(),(dir/"unused-booking.db").u8string(),0};
    WindowsOwnedDemoProcess native(settings,dir.filename().u8string());
    WindowsConnectionObserver table;
    PcapLoopbackCapture pcap;
    SampleCapture packets;
    Snapshots snapshots;
    Target scripted;
    OwnedDemoProcess& process=replay ? static_cast<OwnedDemoProcess&>(scripted) : native;
    ConnectionObserver& connections=replay ? static_cast<ConnectionObserver&>(snapshots) : table;
    PacketCapture& capture=live ? static_cast<PacketCapture&>(pcap) : packets;
    if(!replay) {
        take(native.start(SteadyTime::clock::now()+3s));
        awaitFile(dir/"port");
        std::ifstream input(dir/"port");
        input>>port;
        check(input.good() && port && port<=65535,"invalid fixture endpoint");
    }
    const auto cfg=limits(static_cast<std::uint16_t>(port));
    settings.loopbackPort=cfg.loopbackPort;
    std::vector<Evidence> observations;
    std::vector<std::string> versions;
    std::size_t candidates=0;
    CaptureStatistics quality{};
    IncidentId id;
    {
        SqliteIncidentRepository store({db,2s,SqliteOpenMode::InitializeNew});
        PlanPolicy policy(settings);
        DiagnosticAgent agent(policy,utcNow);
        RepairExecutor executor(process,store,policy,utcNow);
        DatabaseVerifier database;
        RecoveryVerifier verifier(process,database,settings,utcNow);
        IncidentStateMachine machine;
        IncidentOrchestrator core(store,agent,executor,verifier,machine,utcNow,32);
        take(core.reconcileAfterRestart());
        // Composition follows P3-R2. Library callbacks only hand off metadata.
        // All SQLite work runs after tick, on the same serialized owner.
        Monitor* bridge=nullptr;
        HttpSessionTracker http(cfg,[&](const HttpObservation& h){ bridge->receiveHttp(h); },utcNow);
        TcpStreamDecoder tcp(cfg,[&](const StreamChunk& c){ take(http.accept(c)); });
        Monitor monitor(capture,tcp,http,process,connections,[&](const Evidence& e) {
            observations.push_back(e);
        },utcNow);
        bridge=&monitor;
        take(monitor.start(cfg));
        std::size_t next=0;
        const auto drain=[&] {
            while (next<observations.size()) {
                const auto& e=observations[next++];
                const auto* p=std::get_if<ProcessObservation>(&e.observation);
                const auto* h=std::get_if<HttpObservation>(&e.observation);
                const bool abnormalExit=p && p->state==ProcessState::Exited && !p->controllerRequestedStop;
                const bool serverError=h && !h->captureUncertain && h->outcome==HttpOutcome::Completed &&
                    h->statusCode && *h->statusCode>=500 && *h->statusCode<=599;
                const auto before=take(core.view());
                check(before.durable,"unconfirmed state");
                if (!before.current && !abnormalExit && !serverError) {
                    check(take(store.loadPending()).empty() && take(store.history(0,1)).empty(),"false incident");
                    continue;
                }
                if (before.current) id=before.current->incident.id;
                else id="rs11-"+e.id;
                const auto revision=before.current ? before.current->incident.revision : 0;
                take(core.enqueue({"event-"+e.id,id,revision,utcNow(),e}));
                check(take(core.processPending(1,SteadyTime::clock::now()+2s))==1,"event not consumed");
                const auto after=take(core.view());
                check(after.durable && after.current && after.current->incident.id==id &&
                    after.current->incident.revision==revision+1 &&
                    after.current->incident.evidence.back().id==e.id, "evidence link");
                versions.push_back(codec::Encode(*after.current));
            }
        };
        const auto poll=[&] {
            const auto status=monitor.tick(SteadyTime::clock::now()+100ms);
            drain();
            take(status);
        };
        poll();
        const auto initial=std::get<ProcessObservation>(observations.at(0).observation);
        check(initial.state==ProcessState::Running && initial.identity.generation==1,"owned startup");
        if (replay) {
            Wire healthy(packets,50100), pipeline(packets,50101), late(packets,50102), failures(packets,50103);
            healthy.open(); healthy.send(true,24,post.substr(0,27)); healthy.send(true,24,post.substr(27));
            healthy.send(false,24,created); healthy.send(true,24,get);
            healthy.send(false,24,ok.substr(0,ok.size()-1)); poll();
            check(observations.size()==2,"premature GET"); healthy.send(false,24,"}"); poll();
            pipeline.open(); pipeline.send(true,24,get+get); pipeline.send(false,24,ok+ok); poll();
            late.open(); late.send(true,24,get); poll(); http.expire(SteadyTime::clock::now()+2100ms); drain();
            check(versions.empty(),"healthy or inconclusive session opened incident");
            failures.open();
            for (int i=0;i<2;++i) { failures.send(true,24,get); failures.send(false,24,error500); }
            poll();
            scripted.state=ProcessState::Exited; poll(); poll();
        } else {
            signal(dir/"go");
            const auto limit=SteadyTime::clock::now()+15s;
            while(SteadyTime::clock::now()<limit) {
                poll();
                if (const auto* p=std::get_if<ProcessObservation>(&observations.back().observation);
                    p && p->state==ProcessState::Exited) break;
                Sleep(2);
            }
            const auto final=take(native.observe());
            check(final.state==ProcessState::Exited && final.exitCode==7U &&
                  final.identity.creationToken==initial.identity.creationToken && !final.controllerRequestedStop,
                  "fixture failed to finish naturally");
        }
        quality=take(capture.statistics());
        check(quality.statisticsAvailable && !quality.uncertain && !quality.packetsDropped,"capture uncertainty");
        monitor.stop(); drain(); bridge=nullptr;
        check(scripted.mutations==0,"unexpected process mutation");
        const auto* last=std::get_if<ProcessObservation>(&observations.back().observation);
        check(last && last->state==ProcessState::Exited && !last->controllerRequestedStop &&
              initial.identity.processId==last->identity.processId,"independent exit event");
        std::cout<<"observations="<<observations.size()<<" packets="<<quality.packetsRead
                 <<" drops="<<quality.packetsDropped<<" versions="<<versions.size()<<'\n';
        check(versions.size()==(quiet ? 1U : 3U),"unexpected incident versions");
        if (!quiet) {
            check(observations.size()==8 && quality.packetsRead>0,"packet or HTTP event count");
            std::vector<HttpObservation> traffic;
            Incident input{}; input.status=IncidentStatus::Diagnosing; input.kind=IncidentKind::HttpErrorResponse;
            for(const auto& e:observations) if(const auto* h=std::get_if<HttpObservation>(&e.observation)) {
                traffic.push_back(*h);
                if(h->statusCode==500U) input.evidence.push_back(e);
                check(h->observedAt==e.observedAt && h->flow.serverPort==port,"flow provenance");
                if (h->ownerSnapshot) {
                    const auto& s=*h->ownerSnapshot;
                    check(s.attribution==Attribution::SnapshotCandidate && s.expectedTarget &&
                          s.expectedTarget->creationToken==initial.identity.creationToken &&
                          s.expectedTarget->processId==initial.identity.processId,"candidate mismatch");
                    ++candidates;
                }
                std::cout<<"HTTP ordinal="<<h->requestOrdinal<<" status="<<h->statusCode.value_or(0)
                         <<" unknown="<<h->captureUncertain<<" observed_us="
                         <<(h->observedInterval ? h->observedInterval->count() : -1)<<'\n';
            }
            check(traffic.size()==6 && traffic[0].method==HttpMethod::Post && traffic[0].statusCode==201U &&
                traffic[1].method==HttpMethod::Get && traffic[1].statusCode==200U &&
                traffic[0].flow==traffic[1].flow && traffic[0].requestOrdinal==1 && traffic[1].requestOrdinal==2 &&
                traffic[2].outcome==HttpOutcome::Unsupported && traffic[2].captureUncertain &&
                traffic[3].outcome==HttpOutcome::ObservationLimitExceeded && traffic[3].captureUncertain &&
                traffic[4].statusCode==500U && traffic[5].statusCode==500U && candidates>0,"HTTP sequence or snapshots");
            const auto now=utcNow();
            check(!rivive::rs25::evaluate({input,initial.identity,cfg.loopbackPort,"",now-5s,now,{},false,2})
                .proposedAction,"candidate-only proposal");
        }
        inspect(dir);
        std::cout<<"candidates="<<candidates<<" serial="<<(!quiet)<<" naturalExit=1\n";
    }
    {
        SqliteIncidentRepository reopened({db,2s,SqliteOpenMode::OpenExisting});
        const auto pending=take(reopened.loadPending());
        const auto history=take(reopened.history(0,10));
        check(pending.size()==1 && history.size()==versions.size() &&
              codec::Encode(pending.front())==versions.back(),"open incident lost");
        const auto& r=pending.front();
        check(r.incident.kind==(quiet ? IncidentKind::ProcessExited : IncidentKind::HttpErrorResponse) &&
              r.incident.status==IncidentStatus::Detected && r.incident.evidence.size()==versions.size() &&
              r.incident.plans.empty() && r.incident.approvals.empty() && r.attempts.empty() &&
              r.executions.empty(),"incident state or side effect");
        for (std::size_t n=0;n<history.size();++n)
            check(codec::Encode(history[history.size()-1-n])==versions[n],"immutable history mismatch");
    }
    inspect(dir);
    std::cout<<"PASS mode="<<mode<<" packets="<<quality.packetsRead<<" dropped=0 candidates="<<candidates
             <<" observations="<<observations.size()<<" versions="<<versions.size()
             <<" active=1 falseIncidents=0 automaticActions=0 attempts=0 reopened=1\n";
    for(const char* name:{"incidents.db","incidents.db-wal","incidents.db-shm","incidents.db-journal","port","go"})
        fs::remove(dir/name);
    fs::remove(dir);
}
}

int main(int argc,char** argv) try {
    check(argc==2,"expected replay, exit, fixture or live");
    const std::string mode=argv[1];
    if (mode=="quiet-child" || mode=="http-child" || mode=="fixture")
        return child(mode=="quiet-child",mode=="fixture");
    integration(mode,fs::absolute(argv[0]));
    return 0;
} catch(const std::exception& e) { std::cerr<<"FAIL "<<e.what()<<'\n'; return 1; }
