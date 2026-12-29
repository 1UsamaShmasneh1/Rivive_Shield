// Opt-in desktop acceptance. Only the same executable, one loopback connection,
// and a fresh test database are used. No booking mutation or production target.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <sqlite3.h>
#include "OwnedDiagnosisBridge.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using namespace rivive::p3_draft;
using namespace rivive::rs25;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using S = IncidentStatus;
using Db = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

UtcTime now() { return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now()); }
Deadline limit() { return SteadyTime::clock::now()+5s; }
void require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
template<typename T>
T take(Result<T> r) {
    if (const auto* e = std::get_if<Error>(&r)) throw std::runtime_error(e->sanitizedMessage);
    return std::get<T>(std::move(r));
}
Db openDb(const fs::path& path, int flags) {
    sqlite3* raw = nullptr;
    const auto rc = sqlite3_open_v2(path.u8string().c_str(), &raw, flags, nullptr);
    Db db(raw,sqlite3_close);
    require(rc==SQLITE_OK, "Fixture database unavailable");
    return db;
}
void createRooms(const fs::path& path) {
    require(!fs::exists(path),"Expected a new rooms fixture");
    const auto writer = openDb(path,SQLITE_OPEN_CREATE|SQLITE_OPEN_READWRITE);
    require(sqlite3_exec(writer.get(),"PRAGMA foreign_keys=ON;"
        "CREATE TABLE rooms(id INTEGER PRIMARY KEY);"
        "CREATE TABLE bookings(room_id INTEGER REFERENCES rooms(id));"
        "INSERT INTO rooms VALUES(104);",nullptr,nullptr,nullptr)==SQLITE_OK,"Cannot create room fixture");
}
std::string roomsJson() {
    const auto reader = openDb("owned-bookings.sqlite",SQLITE_OPEN_READONLY);
    sqlite3_stmt* raw = nullptr;
    require(sqlite3_prepare_v2(reader.get(),"SELECT json_group_array(id) FROM rooms",-1,&raw,nullptr)==SQLITE_OK,
            "Room query unavailable");
    const std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> q(raw,sqlite3_finalize);
    require(sqlite3_step(raw)==SQLITE_ROW && sqlite3_column_type(raw,0)==SQLITE_TEXT,"Room query failed");
    return reinterpret_cast<const char*>(sqlite3_column_text(raw,0));
}
struct WinsockSession {
    WinsockSession() {
        WSADATA data{};
        require(WSAStartup(MAKEWORD(2,2),&data)==0,"Cannot initialize Winsock");
    }
    ~WinsockSession(){WSACleanup();}
};
struct Stream {
    SOCKET handle;
    explicit Stream(SOCKET s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP)):handle(s) {
        require(s!=INVALID_SOCKET,"Socket unavailable");
    }
    Stream(const Stream&)=delete;
    Stream& operator=(const Stream&)=delete;
    ~Stream(){closesocket(handle);}
    void timeout(DWORD ms) const {
        for(int opt:{SO_SNDTIMEO,SO_RCVTIMEO})
            require(setsockopt(handle,SOL_SOCKET,opt,reinterpret_cast<const char*>(&ms),sizeof(ms))==0,
                    "Cannot enforce socket timeout");
    }
    void write(const std::string& data) const {
        std::size_t offset=0;
        while (offset < data.size()) {
            int n=send(handle,data.data()+offset,static_cast<int>(data.size()-offset),0);
            require(n>0,"HTTP send failed");
            offset+=static_cast<std::size_t>(n);
        }
    }
    // Fixed wire fixture. Validate every response byte, including the complete
    // header and body, before creating an observation.
    void expect(const std::string& exact) const {
        std::string received;
        while (received.size()<exact.size()) {
            char buffer[1024];
            const int n=recv(handle,buffer,sizeof(buffer),0);
            require(n>0,"Incomplete HTTP exchange");
            received.append(buffer,static_cast<std::size_t>(n));
            require(exact.compare(0,received.size(),received)==0,"Unexpected room response or request");
        }
    }
};
sockaddr_in local(unsigned short port) {
    sockaddr_in addr{};
    addr.sin_family=AF_INET;
    addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    addr.sin_port=htons(port);
    return addr;
}
unsigned short portOf(SOCKET s) {
    sockaddr_in addr{};
    int size=sizeof(addr);
    require(getsockname(s,reinterpret_cast<sockaddr*>(&addr),&size)==0,"Cannot read socket endpoint");
    return ntohs(addr.sin_port);
}
unsigned short bindLocal(SOCKET s,unsigned short port) {
    const BOOL exclusive=TRUE;
    require(setsockopt(s,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,reinterpret_cast<const char*>(&exclusive),sizeof(exclusive))==0,
            "Exclusive port binding unavailable");
    auto address=local(port);
    require(bind(s,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0,"Fixture port busy");
    return portOf(s);
}
std::string request(unsigned short port) {
    return "GET /api/rooms HTTP/1.1\r\nHost: 127.0.0.1:"+std::to_string(port)+"\r\nConnection: keep-alive\r\n\r\n";
}
std::string response(bool fault,const std::string& json) {
    return std::string("HTTP/1.1 ")+(fault?"503 Service Unavailable":"200 OK")+
        "\r\nContent-Type: application/json\r\nContent-Length: "+std::to_string(json.size())+
        "\r\nConnection: keep-alive\r\n\r\n"+json;
}
bool readable(SOCKET s,long seconds) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s,&fds);
    timeval tv{seconds,0};
    return select(0,&fds,nullptr,nullptr,&tv)>0;
}
void worker() {
    WinsockSession winsock;
    unsigned int configured=0;
    std::ifstream config("rs25-port.txt");
    require((config>>configured) && configured>=1024 && configured<=65535 &&
            fs::current_path().filename().wstring().rfind(L"rs25-live-",0)==0,"Invalid fixture configuration");
    const bool fault=fs::exists("inject-503");
    Stream listener;
    const auto port=bindLocal(listener.handle,static_cast<unsigned short>(configured));
    require(listen(listener.handle,1)==0 && readable(listener.handle,10),"No local client");
    Stream client(accept(listener.handle,nullptr,nullptr));
    client.timeout(2000);
    for(int i=0;i<(fault?2:1);++i) {
        if (!readable(client.handle,150)) return;
        client.expect(request(port));
        client.write(response(fault,fault?"{}":roomsJson()));
    }
    // Keep the exact TCP tuple alive for the OS attribution query. On cancel
    // or after verification the parent closes its socket and this worker exits.
    if (readable(client.handle,150)) {
        char ch{};
        (void)recv(client.handle,&ch,1,0);
    }
}
std::unique_ptr<Stream> attach(unsigned short port,WindowsOwnedDemoProcess& owner) {
    const auto end=limit();
    while(SteadyTime::clock::now()<end) {
        require(take(owner.observe()).state==ProcessState::Running,"Owned HTTP worker exited");
        auto s=std::make_unique<Stream>();
        s->timeout(2000);
        auto addr=local(port);
        if (connect(s->handle,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0) return s;
        require(WSAGetLastError()==WSAECONNREFUSED,"Cannot connect to fixture");
        std::this_thread::sleep_for(30ms);
    }
    throw std::runtime_error("HTTP worker did not become ready");
}
Evidence readRooms(const Stream& socket,unsigned short port,const ProcessIdentity& identity,
                   const char* id,unsigned ordinal,bool fault,const WindowsConnectionObserver* proof) {
    FlowKey flow{"127.0.0.1",portOf(socket.handle),"127.0.0.1",port};
    std::optional<ConnectionSnapshot> snapshot;
    if(proof) snapshot=take(proof->snapshot(flow,identity));
    const auto start=SteadyTime::clock::now();
    socket.write(request(port));
    socket.expect(response(fault,fault?"{}":"[104]"));
    const auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(SteadyTime::clock::now()-start);
    require(elapsed<=2s,"HTTP observation exceeded two seconds");
    const auto t=now();
    if(proof) snapshot=take(proof->snapshot(flow,identity));
    return {id,t,EvidenceKind::Http,HttpObservation{flow,ordinal,HttpMethod::Get,HttpOutcome::Completed,
        fault?503u:200u,elapsed,t,false,snapshot}};
}
bool ask(const std::wstring& message) {
    return MessageBoxW(nullptr,message.c_str(),L"Rivive Shield | RS-25",
        MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION|MB_RTLREADING|MB_RIGHT|MB_SETFOREGROUND)==IDYES;
}
void waitForEnd(WindowsOwnedDemoProcess& owner) {
    const auto end=limit();
    while(SteadyTime::clock::now()<end) {
        if(take(owner.observe()).state==ProcessState::Exited) return;
        std::this_thread::sleep_for(20ms);
    }
    throw std::runtime_error("Worker did not exit after disconnect");
}
void exercise(const fs::path& dir, bool transportOnly, std::ostream& report) {
    WinsockSession winsock;
    std::vector<wchar_t> path(32768);
    const auto n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    require(n && n<path.size(),"Cannot identify this executable");
    const auto self=fs::path(std::wstring(path.data(),n)).u8string();
    const auto rooms=dir/"owned-bookings.sqlite";
    const auto ledger=dir/"incident.sqlite";
    createRooms(rooms); // The sole write connection is closed on return.
    const auto port=bindLocal(Stream{}.handle,0);
    {
        std::ofstream cfg(dir/"rs25-port.txt");
        std::ofstream fault(dir/"inject-503");
        require((cfg<<port<<std::endl) && (fault<<"first launch"<<std::endl),"Fixture preparation failed");
    }
    const TargetConfiguration config{"RS25 HTTP fixture",self,{"--rs25-http-worker"},dir.u8string(),rooms.u8string(),port};
    WindowsOwnedDemoProcess owner(config,dir.filename().u8string());
    WindowsConnectionObserver tcp;
    if (transportOnly) {
        // Only a wire-format/fixture smoke test. No decision, claim or recovery.
        for (bool fault : {true,false}) {
            const auto identity=take(owner.start(limit()));
            auto client=attach(port,owner);
            (void)readRooms(*client,port,identity,"wire",1,fault,nullptr);
            if (fault) (void)readRooms(*client,port,identity,"wire2",2,true,nullptr);
            client.reset();
            waitForEnd(owner);
            if (fault) require(fs::remove(dir/"inject-503"),"Failed to release injected fault");
        }
        report<<"PASS transport only: GET /api/rooms 503, 503, then 200 and [104] after relaunch"<<std::endl;
        return;
    }
    const auto id=dir.filename().u8string();
    const PlanPolicy policy(config);
    const IncidentStateMachine machine;
    const DatabaseVerifier database;
    DiagnosticAgent agent(policy,now);
    RecoveryVerifier verifier(owner,database,config,now);
    OwnedDiagnosisBridge bridge(owner,tcp,policy);
    {
        SqliteIncidentRepository store({ledger.u8string(),1s,SqliteOpenMode::InitializeNew});
        RepairExecutor executor(owner,store,policy,now);
        IncidentOrchestrator core(store,agent,executor,verifier,machine,now,16);
        take(core.reconcileAfterRestart());
        require(take(core.mayStartForSetup()),"Another incident is active");
        const auto current=[&](){return take(store.load(id));};
        const auto send=[&](const std::string& key,auto payload,Version revision) {
            take(core.enqueue({key,id,revision,now(),payload}));
            require(take(core.processPending(1,limit()))==1,"Event was not committed");
            const auto view=take(core.view());
            const auto saved=current();
            require(view.current && view.durable && view.current->recordVersion==saved.recordVersion &&
                    view.current->incident.status==saved.incident.status,"Unconfirmed operator view");
            report<<saved.recordVersion<<" "<<key<<" revision="<<saved.incident.revision<<std::endl;
        };
        const auto decide=[&](const RepairPlan& plan,const std::wstring& question) {
            const auto before=current();
            require(before.incident.status==S::AwaitingApproval && !before.incident.plans.empty() &&
                before.incident.plans.back().id==plan.id,"No current approval request");
            const bool approved=ask(question+L"\n\nPID "+std::to_wstring(plan.expectedProcess.processId)+
                L"    |    Generation "+std::to_wstring(plan.expectedProcess.generation)+
                L"    |    Plan "+std::to_wstring(plan.revision)+
                L"\nتسري الخطة لدقيقتين. اختيار «لا» يرفض الإجراء.");
            const auto key="operator-"+plan.id;
            report<<"Operator "<<(approved?"approved ":"declined ")<<plan.id<<" plan "<<plan.revision
                  <<" at incident revision "<<before.incident.revision<<std::endl;
            send("decision-"+plan.id,Approval{key,plan.id,plan.revision,id,before.incident.revision,
                approved?ApprovalDecision::Approve:ApprovalDecision::Reject,now(),"interactive operator"},
                before.incident.revision);
            if (!approved) {
                require(current().incident.status==S::Declined && current().attempts.size()==before.attempts.size(),
                        "Decline did not persist safely");
                throw std::runtime_error("Declined. No command issued for the rejected plan.");
            }
            const auto after=current();
            require(after.executions.size()==before.executions.size()+1 &&
                    after.executions.back().attemptId=="attempt-"+key,"No committed result for this approval");
            const auto executed=after.executions.back();
            require(executed.outcome==ExecutionOutcome::Applied && executed.resultingProcess,
                    "Action outcome could not be confirmed");
            return executed;
        };
        const auto original=take(owner.start(limit()));
        auto client=attach(port,owner);
        const auto since=now()-1s;
        const auto running=take(owner.observe());
        auto a=readRooms(*client,port,original,"a",1,true,&tcp);
        auto b=readRooms(*client,port,original,"b",2,true,&tcp);
        report<<"Loopback "<<port<<" PID "<<original.processId<<" two owned 503 responses"<<std::endl;
        send("first",a,0);
        send("running",Evidence{"running",running.observedAt,EvidenceKind::Process,running},1);
        send("second",b,2);
        send("begin",ControlEvent{ControlEventKind::BeginDiagnosis,{},"interactive"},3);
        const auto diagnosis=take(bridge.diagnoseAndPropose(current().incident,port,config.bookingDatabasePath,
            since,now(),false,2,"stop",1,now()+2min));
        require(diagnosis.proposedPlan && diagnosis.proposedPlan->action==ActionId::ForceStopOwnedTarget &&
                diagnosis.audit.matchedRuleId=="RS25-R2","No eligible stop proposal");
        send("stop-plan",diagnosis,4);
        (void)decide(*diagnosis.proposedPlan,
            L"١ من ٣   |   موافقة الإيقاف\n\nأعاد خادم الاختبار المحلي ردّين 503 متتاليين. تأكدنا من ملكية الاتصال.\n"
            L"هل توافق على إيقاف عملية الاختبار المحددة بالقوة؟");
        client.reset();
        const auto stopped=take(owner.observe());
        require(current().incident.status==S::NeedsReview && stopped.controllerRequestedStop &&
                stopped.state==ProcessState::Exited,"Stop was not confirmed");
        send("stop-proof",Evidence{"stopped",stopped.observedAt,EvidenceKind::Process,stopped},current().incident.revision);
        const auto audit=take(database.check(config.bookingDatabasePath,stopped,limit()));
        send("db-proof",Evidence{"audit",audit.checkedAt,EvidenceKind::Database,audit},current().incident.revision);
        const auto checked=current();
        const auto start=take(bridge.proposePostStopStart(checked.incident,original,config.bookingDatabasePath,
            audit,audit.writersConfirmedStopped,since,now(),"start",2,now()+2min));
        report<<"Confirmed stop. Read-only SQLite integrity and foreign keys passed"<<std::endl;
        send("start-plan",DiagnosisResult{checked.incident.kind,start,{"RS25-P3-R2-v1",{},start.evidenceRefs,now()},
             start.explanation},checked.incident.revision);
        require(fs::remove(dir/"inject-503"),"Cannot end the first-launch fixture fault");
        const auto started=decide(start,
            L"٢ من ٣   |   موافقة تشغيل جديدة\n\nتأكد الإيقاف ونجح فحص سلامة SQLite والمفاتيح الخارجية للقراءة فقط.\n"
            L"انتهت محاكاة عطل 503. هل توافق على تشغيل نسخة جديدة من خادم الاختبار؟");
        const auto verifying=current();
        const auto fresh=started.resultingProcess->identity;
        require(verifying.incident.status==S::Verifying && fresh.generation>original.generation &&
                verifying.attempts.size()==2,"Expected a new generation awaiting verification");
        client=attach(port,owner);
        report<<"New PID "<<fresh.processId<<" generation "<<fresh.generation<<" Verifying"<<std::endl;
        std::vector<Evidence> observations;
        const bool requested=ask(L"٣ من ٣   |   التحقق الوظيفي\n\nهل تريد إرسال طلب GET /api/rooms إلى خادم الاختبار الجديد؟\n"
            L"سنتحقق من الغرفة 104 وملكية الاتصال دون إضافة أي حجز.\n\nPID "+std::to_wstring(fresh.processId));
        if (requested) {
            try {
                observations.push_back(readRooms(*client,port,fresh,"operator-get",1,false,&tcp));
                report<<"GET /api/rooms HTTP 200 [104], confirmed TCP owner"<<std::endl;
            } catch(const std::exception& ex) { report<<"GET failed: "<<ex.what()<<std::endl; }
        }
        const auto batch=take(verifier.verify(start,verifying.attempts.back(),started,audit,observations,limit()));
        report<<"Independent checks: process="<<(batch.processCheck==CheckOutcome::Passed?"PASS":"NOT PASS")
              <<" database="<<(batch.databaseCheck==CheckOutcome::Passed?"PASS":"NOT PASS")
              <<" functional="<<(batch.functionalCheck==CheckOutcome::Passed?"PASS":"NOT PASS")<<std::endl;
        send("verification",batch,verifying.incident.revision);
        const bool recovered=current().incident.status==S::Recovered;
        client.reset(); // The single-client worker exits naturally after the check.
        waitForEnd(owner);
        require(recovered && requested && batch.processCheck==CheckOutcome::Passed &&
                batch.databaseCheck==CheckOutcome::Passed && batch.functionalCheck==CheckOutcome::Passed,
                "NeedsReview. Independent verification did not pass.");
    }
    SqliteIncidentRepository reopened({ledger.u8string(),1s,SqliteOpenMode::OpenExisting});
    const auto restored=take(reopened.load(id));
    const auto history=take(reopened.history(0,20));
    require(restored.incident.status==S::Recovered && restored.incident.approvals.size()==2 &&
        restored.incident.approvals[0].id!=restored.incident.approvals[1].id &&
        restored.attempts.size()==2 && restored.executions.size()==2 && restored.verifications.size()==1 &&
        restored.attempts[0].status==AttemptStatus::Succeeded && restored.attempts[1].status==AttemptStatus::Succeeded &&
        history.size()==restored.recordVersion && history.front().incident.status==S::Recovered &&
        take(reopened.loadPending()).empty(),"Durable recovery could not be confirmed on reopen");
    for (std::size_t index=0; index<restored.attempts.size(); ++index) {
        const auto& attempt=restored.attempts[index];
        const auto& decision=restored.incident.approvals[index];
        require(decision.decision==ApprovalDecision::Approve && decision.id==attempt.approvalId &&
                decision.planId==attempt.planId && decision.planRevision==attempt.planRevision &&
                attempt.dispatchClaimedAt && restored.executions[index].attemptId==attempt.id &&
                restored.executions[index].outcome==ExecutionOutcome::Applied,
                "Claim/decision history mismatch");
        int commits=0;
        for (const auto& snapshot:history) {
            if(snapshot.incident.status==S::Executing && !snapshot.attempts.empty() &&
               snapshot.attempts.back().id==attempt.id && snapshot.attempts.back().status==AttemptStatus::Dispatching &&
               snapshot.incident.revision==decision.incidentRevision+1) ++commits;
        }
        require(commits==1,"Expected one committed dispatch per decision");
    }
    report<<"PASS RS25 Recovered after reopen. Approvals=2 claims=2 versions="<<restored.recordVersion<<std::endl;
}
} // namespace

int runTestHttpWorker() {
    try { worker(); return 0; }
    catch (...) {return 1;}
}
int runInteractiveRecovery(bool transportOnly) {
    fs::path dir;
    std::ofstream report;
    try {
        if (!transportOnly && !ask(L"اختبار Rivive Shield المحلي\n\nسيُشغّل خادمًا تجريبيًا خاصًا ويُرسل طلبَي GET على الجهاز نفسه لمحاكاة 503.\n"
            L"سنطلب موافقتين مستقلتين للإيقاف والتشغيل ثم نطلب منك بدء فحص الغرف.\n"
            L"تغلق عملية الاختبار عند انتهاء الجلسة. لا تُستخدم بيانات الحجز الفعلية.\n\nهل تريد البدء؟")) return 2;
        dir=fs::temp_directory_path()/("rs25-live-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
        require(fs::create_directory(dir),"Cannot reserve private test directory");
        if (!transportOnly) {
            report.open(dir/"result.txt");
            require(report.good(),"Cannot create acceptance log");
            report<<"RS25 interactive acceptance "<<dir.filename().u8string()<<std::endl;
            std::cout<<"Report: "<<(dir/"result.txt").u8string()<<std::endl;
        }
        exercise(dir,transportOnly,transportOnly?std::cout:report);
        if (transportOnly) {
            fs::remove(dir/"owned-bookings.sqlite");
            fs::remove(dir/"rs25-port.txt");
            fs::remove(dir);
        } else {
            std::cout<<"PASS RS25 Recovered after reopen. Approvals=2 claims=2"<<std::endl;
            const auto summary=L"PASS RS25 | Recovered\n\nنجح فحص العملية وSQLite وطلب الغرف. تأكد حفظ التعافي بعد إعادة الفتح.\n"
                L"انتهت عملية الاختبار.\n\n"+(dir/"result.txt").wstring();
            MessageBoxW(nullptr,summary.c_str(),L"Rivive Shield | RS-25",MB_OK|MB_ICONINFORMATION|MB_RTLREADING);
        }
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"RS25 check stopped: "<<e.what()<<std::endl;
        if (!transportOnly) {
            if (report.is_open()) report<<"STOP "<<e.what()<<std::endl;
            const auto msg=std::string("No verified recovery.\n")+e.what()+
                (report.is_open()?"\n\n"+(dir/"result.txt").u8string():"");
            MessageBoxA(nullptr,msg.c_str(),"Rivive Shield | RS-25",MB_OK|MB_ICONWARNING);
        }
        return 1;
    }
}
