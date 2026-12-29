#include "p3_draft.hpp"
#include "OwnedDiagnosisBridge.h"
#include "Schema.h"
#include <sqlite3.h>
#include <filesystem>
#include <future>
#include <map>
#include <iostream>
#include <thread>
#include <memory>
#include <stdexcept>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {
using namespace rivive::p3_draft;
using namespace rivive::rs25;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
UtcTime now() {return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());}
Deadline deadline(){return SteadyTime::clock::now()+5s;}
void check(bool ok,const char* msg) {if(!ok) throw std::runtime_error(msg);}
template<class T>
T value(Result<T> result) {
    if (const auto* e = std::get_if<Error>(&result)) throw std::runtime_error(e->sanitizedMessage);
    return std::get<T>(std::move(result));
}
void sql(const fs::path& path, const char* statement, bool create=false) {
    sqlite3* handle=nullptr;
    const int rc=sqlite3_open_v2(path.u8string().c_str(),&handle,
        SQLITE_OPEN_READWRITE | (create ? SQLITE_OPEN_CREATE : 0),nullptr);
    const std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(handle,sqlite3_close);
    check(rc==SQLITE_OK && sqlite3_exec(handle,statement,nullptr,nullptr,nullptr)==SQLITE_OK,
        "Fixture SQL failed");
}
// Replay typed inputs against every status. The expected mapping is read
// from the pinned policy JSON, independently of IncidentStateMachine::apply.
void verifyMatrix(const std::vector<IncidentRecord>& history, const VerificationBatch& synthetic) {
    using S=IncidentStatus;
    const std::map<std::string,S> states{{"Detected",S::Detected},{"Diagnosing",S::Diagnosing},
        {"AwaitingApproval",S::AwaitingApproval},{"Executing",S::Executing},{"Verifying",S::Verifying},
        {"NeedsReview",S::NeedsReview},{"Recovered",S::Recovered},{"Declined",S::Declined},{"Unresolved",S::Unresolved}};
    using Key=std::pair<S,std::string>;
    std::map<Key,S> expected;
    sqlite3* raw=nullptr;
    check(sqlite3_open(":memory:",&raw)==SQLITE_OK,"Policy reader unavailable");
    const std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    sqlite3_stmt* q=nullptr;
    check(sqlite3_prepare_v2(raw,"SELECT value->>'source',value->>'event',value->>'target' "
        "FROM json_each(?1,'$.transitions')",-1,&q,nullptr)==SQLITE_OK,"Policy query failed");
    const std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(q,sqlite3_finalize);
    check(sqlite3_bind_text(q,1,rs25TransitionPolicy,-1,SQLITE_STATIC)==SQLITE_OK,"Policy lookup failed");
    const auto field=[&](int index){return std::string(reinterpret_cast<const char*>(sqlite3_column_text(q,index)));};
    while(sqlite3_step(q)==SQLITE_ROW) {
        check(expected.emplace(Key{states.at(field(0)),field(1)},states.at(field(2))).second,"Duplicate policy edge");
    }
    check(expected.size()==24 && history.size()==14,"Unexpected policy or history size");
    const auto version=[&](Version n)->const IncidentRecord& {
        for(const auto& r:history) if(r.recordVersion==n) return r;
        throw std::runtime_error("Missing committed snapshot");
    };
    IncidentStateMachine machine;
    int permitted=0, rejected=0, stale=0;
    const auto probe=[&](const std::string& label,Version source,auto payload) {
        auto r=version(source);
        IncidentEvent e{"matrix-"+label,r.incident.id,r.incident.revision,now(),payload};
        for (const auto& state : states) {
            r.incident.status=state.second;
            const auto found=expected.find({state.second,label});
            const auto actual=machine.apply(r,e);
            if (found==expected.end()) {
                if(!std::holds_alternative<Error>(actual)) throw std::runtime_error("Unexpected "+state.first+" "+label);
                ++rejected;
                continue;
            }
            const auto* t=std::get_if<Transition>(&actual);
            if (!t || t->from!=state.second) throw std::runtime_error("Rejected "+state.first+" "+label);
            if (label=="Approve") {
                // The typed decision prepares only. Check the committed SQL edge independently.
                check(t->to==S::AwaitingApproval && t->nextRevision==r.incident.revision &&
                      version(6).incident.status==S::AwaitingApproval &&
                      version(7).incident.status==found->second &&
                      version(7).incident.revision==r.incident.revision+1,"Approval bypassed durable claim");
            } else {
                check(t->to==found->second && t->reason==label && t->nextRevision==r.incident.revision+1,
                      "Wrong transition or revision");
            }
            ++permitted;
            auto invalid=e;
            --invalid.expectedRevision;
            check(std::holds_alternative<Error>(machine.apply(r,invalid)),"Stale transition accepted");
            ++stale;
        }
    };
    probe("BeginDiagnosis",3,ControlEvent{ControlEventKind::BeginDiagnosis,{},"begin"});
    const auto& stop=version(5).incident;
    probe("PlanReady",4,DiagnosisResult{stop.kind,stop.plans.back(),stop.ruleAudits.back(),{}});
    probe("NoPlan",4,DiagnosisResult{stop.kind,{},{"RS25-P3-R2-v1",{},{},now()},{}});
    auto decision=version(6).incident.approvals.back();
    probe("Approve",5,decision);
    decision.decision=ApprovalDecision::Reject;
    probe("Reject",5,decision);
    probe("PlanInvalidated",5,ControlEvent{ControlEventKind::PlanInvalidated,{},"stale"});
    auto stopResult=version(8).executions.back();
    probe("StopConfirmed",7,stopResult);
    probe("StartConfirmed",13,version(14).executions.back());
    stopResult.resultingProcess.reset();
    stopResult.outcome=ExecutionOutcome::KnownFailure;
    stopResult.failure=Error{ErrorCode::Conflict,"test"};
    probe("ActionFailed",7,stopResult);
    stopResult.outcome=ExecutionOutcome::Uncertain;
    probe("ActionUncertain",7,stopResult);
    probe("VerificationPassed",14,synthetic);
    auto incomplete=synthetic;
    incomplete.functionalCheck=CheckOutcome::NotRun;
    incomplete.evidence.pop_back();
    probe("VerificationIncomplete",14,incomplete);
    const auto& ready=version(11).incident;
    probe("StartPlanReady",10,DiagnosisResult{ready.kind,ready.plans.back(),ready.ruleAudits.back(),{}});
    probe("ManualStopProposal",3,ControlEvent{ControlEventKind::ManualStopProposal,stop.plans.back(),"manual"});
    probe("AppendObservation",2,version(3).incident.evidence.back());
    check(permitted==24 && rejected==111 && stale==24,"Transition coverage gap");
    std::cout<<"PASS policy matrix: 24 allowed, 111 rejected, 24 stale rejected"<<std::endl;
}
void scenario(const fs::path& dir, const std::string& name, const std::string& exe) {
    check(fs::create_directory(dir),"Disposable scenario directory unavailable");
    const auto path=dir/"incident.sqlite";
    const auto booking=dir/"owned-bookings.sqlite";
    sql(booking,"PRAGMA foreign_keys=OFF;CREATE TABLE rooms(id INTEGER PRIMARY KEY);"
                "CREATE TABLE bookings(room_id INTEGER REFERENCES rooms(id));INSERT INTO rooms VALUES(1);",true);
    sql(booking,name=="invalid" ? "INSERT INTO bookings VALUES(2)" : "INSERT INTO bookings VALUES(1)");
    const TargetConfiguration cfg{"fixture",exe,{"--rs25-owned-worker"},dir.u8string(),booking.u8string(),18089};
    const SqliteConfiguration fresh{path.u8string(),1s,SqliteOpenMode::InitializeNew};
    const SqliteConfiguration existing{path.u8string(),1s,SqliteOpenMode::OpenExisting};
    const std::string id="incident-"+name;
    WindowsOwnedDemoProcess owner(cfg,"fixture-"+name);
    const PlanPolicy policy(cfg);
    const DatabaseVerifier database;
    const IncidentStateMachine machine;
    DiagnosticAgent agent(policy,now);
    RecoveryVerifier verifier(owner,database,cfg,now);
    WindowsConnectionObserver connections;
    OwnedDiagnosisBridge bridge(owner,connections,policy);
    {
        SqliteIncidentRepository store(fresh);
        RepairExecutor executor(owner,store,policy,now);
        IncidentOrchestrator core(store,agent,executor,verifier,machine,now,16);
        value(core.reconcileAfterRestart());
        check(value(core.mayStartForSetup()),"Unexpected active incident");
        const auto target=value(owner.start(deadline()));
        auto current=[&](){return value(store.load(id));};
        auto send=[&](const std::string& eventId,auto payload,Version revision){
            value(core.enqueue({eventId,id,revision,now(),payload}));
            check(value(core.processPending(1,deadline()))==1,"Missing committed event");
            const auto view=value(core.view());
            check(view.durable && view.current && view.current->recordVersion==current().recordVersion,
                  "Published view differs from commit");
        };
        const auto running=value(owner.observe());
        check(running.state==ProcessState::Running,"Fixture did not start");
        const auto at=now();
        const FlowKey flow{"127.0.0.1",51357,"127.0.0.1",cfg.loopbackPort};
        const auto http=[&](const char* ref,std::uint64_t ordinal) {
            return Evidence{ref,at,EvidenceKind::Http,HttpObservation{flow,ordinal,HttpMethod::Get,
                HttpOutcome::Completed,503,1ms,at,false,ConnectionSnapshot{flow,at,at,target,Attribution::SnapshotCandidate}}};
        };
        send("e1",http("a",1),0);
        const auto first=current();
        auto other=first;
        other.incident.id="conflicting-incident";
        other.acceptedEventIds={"conflicting-event"};
        SqliteIncidentRepository second(existing);
        check(std::holds_alternative<Error>(second.save(other,0)) && value(second.loadPending()).size()==1,
              "Second incident was admitted");
        send("e2",Evidence{"running",running.observedAt,EvidenceKind::Process,running},1);
        send("e3",http("b",2),2);
        send("begin",ControlEvent{ControlEventKind::BeginDiagnosis,{},"fixture"},3);
        const auto initial=current();
        check(initial.incident.evidence.size()==3 && initial.incident.status==IncidentStatus::Diagnosing &&
              value(second.load(id)).incident.evidence.at(1).observedAt==running.observedAt,
              "Evidence not aggregated durably");
        // The fixture injects controlled HTTP inputs. This is not a native
        // GetExtendedTcpTable observation or a production authorization path.
        const std::vector<EvidenceId> simulatedAttribution{"a","b"};
        if (name=="valid") {
            const auto negative=[&](IncidentKind kind,std::vector<Evidence> observations,
                                    const char* reason,bool dbFailure=false) {
                auto sample=initial.incident;
                sample.kind=kind;
                sample.evidence=std::move(observations);
                const auto outcome=value(buildProposal({sample,target,cfg.loopbackPort,cfg.bookingDatabasePath,
                    at-1s,now(),simulatedAttribution,false,2},"test",1,now()+1min,
                    [&](const RepairPlan& p,const Incident& i,UtcTime t){return policy.validate(p,i,t);}));
                check(!outcome.proposedPlan && (dbFailure ? outcome.audit.matchedRuleId=="RS25-R3" :
                      !outcome.audit.matchedRuleId),reason);
            };
            const auto& live=initial.incident.evidence.at(1);
            auto ok=http("a",1);
            std::get<HttpObservation>(ok.observation).statusCode=200u;
            Evidence healthyDb{"db",at,EvidenceKind::Database,DatabaseCheck{
                CheckOutcome::Passed,CheckOutcome::Passed,false,at,{},target,cfg.bookingDatabasePath}};
            const auto symptom=IncidentKind::HttpErrorResponse;
            negative(symptom,{live,ok,healthyDb},"N01 healthy");
            auto unknown=http("b",2);
            std::get<HttpObservation>(unknown.observation).ownerSnapshot->attribution=Attribution::Unknown;
            negative(symptom,{http("a",1),unknown},"N02 unknown owner");
            auto limited=http("b",2);
            std::get<HttpObservation>(limited.observation).outcome=HttpOutcome::ObservationLimitExceeded;
            negative(symptom,{live,http("a",1),limited},"N03 limit");
            negative(symptom,{},"N04 empty");
            auto contradictory=live;
            std::get<ProcessObservation>(contradictory.observation).state=ProcessState::Exited;
            negative(IncidentKind::ProcessExited,{contradictory,ok},"N05 contradiction");
            std::get<DatabaseCheck>(healthyDb.observation).integrity=CheckOutcome::Failed;
            negative(IncidentKind::DatabaseCheckFailed,{healthyDb},"N06 failed check",true);
            negative(IncidentKind::Unknown,{live,http("a",1),http("b",2)},"N08 unknown");
            negative(symptom,{live,http("a",1)},"N09 transient");
            negative(symptom,{live,http("a",1),http("b",1)},"N09 duplicate");
            check(current().recordVersion==initial.recordVersion && value(owner.observe()).state==ProcessState::Running,
                  "Negative rules changed live state");
            std::cout<<"PASS compiled proposals N01-N06, N08, N09 (controlled inputs)"<<std::endl;
        }
        const auto proposal=value(buildProposal({initial.incident,target,cfg.loopbackPort,cfg.bookingDatabasePath,
            at-1s,now(),simulatedAttribution,false,2},"stop",1,now()+1min,
            [&](const RepairPlan& p,const Incident& i,UtcTime t){return policy.validate(p,i,t);}));
        check(proposal.proposedPlan && proposal.proposedPlan->action==ActionId::ForceStopOwnedTarget,
              "Missing stop proposal");
        send("proposal",proposal,4);
        const auto awaiting=current();
        const auto approve=[&](const std::string& key,const RepairPlan& plan) {
            const auto revision=current().incident.revision;
            send("approve-"+key,Approval{key,plan.id,plan.revision,id,revision,ApprovalDecision::Approve,
                now(),"local fixture operator"},revision);
        };
        check(awaiting.incident.status==IncidentStatus::AwaitingApproval &&
              std::holds_alternative<Error>(executor.executeOnce("stop","yes","attempt-yes",id,deadline())) &&
              value(owner.observe()).state==ProcessState::Running,"Dispatched before approval");
        if (name=="rollback" || name=="lost-receipt") {
            // Seed the exact pre-claim crash boundary. An ordinary owner tick
            // now consumes a fresh preparation receipt without returning it.
            auto seed=awaiting;
            const auto when=now();
            seed.incident.approvals.push_back({"yes","stop",1,id,seed.incident.revision,
                ApprovalDecision::Approve,when,"local fixture operator"});
            seed.attempts.push_back({"attempt-yes",id,"stop",1,"yes",AttemptStatus::Prepared,when,{}});
            seed.acceptedEventIds.push_back("approve-yes");
            ++seed.recordVersion;
            value(store.save(seed,awaiting.recordVersion));
        } else approve("yes",*proposal.proposedPlan);
        const auto snapshots=value(second.history(0,3));
        const auto ready=snapshots.back().recordVersion==awaiting.recordVersion+1 ? snapshots.back() : current();
        check(ready.incident.revision==awaiting.incident.revision &&
            ready.recordVersion==awaiting.recordVersion+1 && ready.attempts.back().status==AttemptStatus::Prepared,
            "Incorrect prepare phase");
        check(std::holds_alternative<Error>(second.claimDispatch(id,"attempt-yes",awaiting.recordVersion,now())),
              "Stale claim granted");
        if (name=="rollback") {
            sql(path,"CREATE TRIGGER fail_history BEFORE INSERT ON record_history BEGIN SELECT RAISE(ABORT,'fixture'); END;");
            check(std::holds_alternative<Error>(executor.executeOnce("stop","yes","attempt-yes",id,deadline())),
                  "Rejected transaction returned execution");
            sql(path,"DROP TRIGGER fail_history");
            check(current().recordVersion==ready.recordVersion && current().attempts.back().status==AttemptStatus::Prepared &&
                value(second.history(0,1)).front().recordVersion==ready.recordVersion &&
                value(owner.observe()).state==ProcessState::Running,"Failed history insert was not atomic");
        } else if (name=="lost-receipt") {
            // Two independent writers contend at the same revision. Intentionally
            // discard the sole receipt to simulate loss after COMMIT.
            std::promise<void> release;
            const auto gate=release.get_future().share();
            const auto compete=[&](IncidentRepository& repository) {
                gate.wait();
                return repository.claimDispatch(id,"attempt-yes",ready.recordVersion,now());
            };
            auto contender=std::async(std::launch::async,compete,std::ref(second));
            release.set_value();
            const auto left=compete(store);
            const auto right=contender.get();
            check(std::holds_alternative<DispatchReceipt>(left)!=std::holds_alternative<DispatchReceipt>(right),
                  "Concurrent claims did not produce exactly one durable receipt");
            const auto& loser=std::holds_alternative<Error>(left) ? left : right;
            check(std::get<Error>(loser).code==ErrorCode::Stale && current().recordVersion==ready.recordVersion+1,
                  "Losing claim mutated the record");
            check(value(second.load(id)).incident.status==IncidentStatus::Executing &&
                  std::holds_alternative<Error>(executor.executeOnce("stop","yes","attempt-yes",id,deadline())) &&
                  value(owner.observe()).state==ProcessState::Running,"Historical receipt invoked stop");
        } else {
            check(snapshots.size()==3 && snapshots.front().executions.size()==1,"Missing serialized stop");
            const auto stopped=snapshots.front().executions.back();
            const auto claimed=snapshots.at(1);
            check(claimed.incident.status==IncidentStatus::Executing && claimed.incident.revision==ready.incident.revision+1 &&
                  claimed.recordVersion==ready.recordVersion+1 && claimed.attempts.back().status==AttemptStatus::Dispatching &&
                  current().recordVersion==claimed.recordVersion+1 &&
                  stopped.outcome==ExecutionOutcome::Applied && stopped.resultingProcess &&
                  std::holds_alternative<Error>(second.claimDispatch(id,"attempt-yes",ready.recordVersion,now())),
                  "Stop claim not atomic or unique");
            const auto stoppedObs=value(owner.observe());
            check(current().incident.status==IncidentStatus::NeedsReview && stoppedObs.controllerRequestedStop &&
                  stoppedObs.state==ProcessState::Exited,"Confirmed stop did not enter NeedsReview");
            send("stop-proof",Evidence{"stopped",stoppedObs.observedAt,EvidenceKind::Process,stoppedObs},
                 current().incident.revision);
            const auto audit=value(database.check(cfg.bookingDatabasePath,stoppedObs,deadline()));
            send("db-proof",Evidence{"audit",audit.checkedAt,EvidenceKind::Database,audit},current().incident.revision);
            const auto checked=current();
            auto start=bridge.proposePostStopStart(checked.incident,target,cfg.bookingDatabasePath,audit,audit.writersConfirmedStopped,at-1s,
                                                   now(),"start",2,now()+1min);
            if (name=="invalid") {
                check(audit.foreignKeys==CheckOutcome::Failed && std::holds_alternative<Error>(start) &&
                      value(owner.observe()).state==ProcessState::Exited && current().attempts.size()==1,
                      "Invalid SQLite check enabled start");
            } else {
                const auto plan=value(start);
                send("start-plan",DiagnosisResult{checked.incident.kind,plan,
                    {"RS25-P3-R2-v1",{},plan.evidenceRefs,now()},plan.explanation},checked.incident.revision);
                const auto waiting=current();
                check(waiting.incident.status==IncidentStatus::AwaitingApproval &&
                    std::holds_alternative<Error>(executor.executeOnce("start","yes","attempt-yes",id,deadline())) &&
                    value(owner.observe()).state==ProcessState::Exited,"Old approval enabled a start");
                approve("fresh",plan);
                check(current().executions.size()==2,"No serialized start result");
                const auto started=current().executions.back();
                check(started.outcome==ExecutionOutcome::Applied && started.resultingProcess &&
                    started.resultingProcess->identity.generation==target.generation+1,
                    "Start failed to produce a new generation");
                const auto verifying=current();
                check(verifying.incident.status==IncidentStatus::Verifying && verifying.attempts.size()==2 &&
                    verifying.executions.size()==2,"Successful start incorrectly declared recovery");
                std::this_thread::sleep_for(15ms);
                const auto batch=value(verifier.verify(plan,verifying.attempts.back(),started,audit,{},deadline()));
                check(batch.processCheck==CheckOutcome::Passed && batch.databaseCheck==CheckOutcome::Passed &&
                    batch.functionalCheck==CheckOutcome::NotRun,"Missing functionality treated as success");
                auto forged=batch;
                forged.functionalCheck=CheckOutcome::Passed;
                check(std::holds_alternative<Error>(machine.apply(verifying,
                    {"unproven",id,verifying.incident.revision,now(),forged})),"Unsupported recovery accepted");
                if (name=="final-rollback") {
                    // Unit-level surrogate for the independently checked HTTP observation.
                    // Force the final history write to fail. No simulated success is committed.
                    const auto when=now();
                    const auto generation=started.resultingProcess->identity;
                    forged.evidence.push_back({"synthetic",when,EvidenceKind::Http,HttpObservation{flow,3,
                        HttpMethod::Get,HttpOutcome::Completed,200,1ms,when,false,
                        ConnectionSnapshot{flow,when,when,generation,Attribution::SnapshotCandidate}}});
                    const IncidentEvent closing{"verify",id,verifying.incident.revision,when,forged};
                    verifyMatrix(value(second.history(0,20)),forged);
                    check(value(machine.apply(verifying,closing)).to==IncidentStatus::Recovered,
                          "Verification transition with complete typed fixture rejected");
                    auto wrong=closing;
                    auto& last=std::get<VerificationBatch>(wrong.payload).evidence.back();
                    std::get<HttpObservation>(last.observation).ownerSnapshot->expectedTarget=target;
                    check(std::holds_alternative<Error>(machine.apply(verifying,wrong)),
                          "Old-generation verification accepted");
                    // A synthetic TCP tuple must fail the live verifier. Test
                    // rollback at the storage boundary separately below.
                    value(core.enqueue(closing));
                    const auto outcome=core.processPending(1,deadline());
                    const auto visible=value(core.view());
                    check(std::holds_alternative<Error>(outcome) && visible.durable && visible.repairsBlocked &&
                          visible.current && visible.current->incident.status==IncidentStatus::Verifying,
                          "Synthetic verification authorized recovery");
                    sql(path,"CREATE TRIGGER fail_closure BEFORE INSERT ON record_history "
                             "WHEN json_extract(NEW.canonical_record_json,'$.incident.status')='Recovered' "
                             "BEGIN SELECT RAISE(ABORT,'fixture'); END;");
                    auto terminal=verifying;
                    terminal.incident.status=IncidentStatus::Recovered;
                    ++terminal.incident.revision;
                    ++terminal.recordVersion;
                    terminal.acceptedEventIds.push_back(closing.id);
                    terminal.verifications.push_back(forged);
                    check(std::holds_alternative<Error>(store.save(terminal,verifying.recordVersion)) &&
                          value(second.load(id)).incident.status==IncidentStatus::Verifying &&
                          value(second.history(0,1)).front().recordVersion==verifying.recordVersion,
                          "Failed closure published a recovery");
                    sql(path,"DROP TRIGGER fail_closure");
                } else {
                    send("verify",batch,verifying.incident.revision);
                    check(current().incident.status==IncidentStatus::NeedsReview,"Missing functional check allowed recovery");
                }
            }
        }
    }
    {
        SqliteIncidentRepository reopened(existing);
        RepairExecutor executor(owner,reopened,policy,now);
        IncidentOrchestrator core(reopened,agent,executor,verifier,machine,now,16);
        value(core.reconcileAfterRestart());
        const auto r=value(reopened.load(id));
        check(!value(core.mayStartForSetup()) && value(reopened.loadPending()).size()==1,
              "An existing incident permitted setup on reopen");
        if (name=="lost-receipt") check(r.incident.status==IncidentStatus::NeedsReview &&
            r.attempts.back().status==AttemptStatus::Uncertain && value(core.view()).repairsBlocked,
            "Unknown dispatch was not blocked after restart");
        if (name=="rollback") check(r.preparedTerminations.size()==1 &&
            r.incident.status==IncidentStatus::Diagnosing,"Unclaimed attempt not retired and invalidated");
        const auto before=value(owner.observe());
        const auto& last=r.attempts.back();
        check(std::holds_alternative<Error>(executor.executeOnce(last.planId,last.approvalId,last.id,id,deadline())),
              "An old attempt was replayed");
        const auto after=value(owner.observe());
        check(before.state==after.state && before.identity.generation==after.identity.generation &&
              value(reopened.load(id)).recordVersion==r.recordVersion,"Replay changed process or database");
        if (after.state==ProcessState::Running) value(owner.forceStop(after.identity,deadline())); // fixture teardown only
        std::cout << "PASS " << name << " reopen, versions=" << r.recordVersion << std::endl;
    }
    fs::remove(path);
    fs::remove(booking);
    fs::remove(dir);
}
} // namespace

int runOwnedAcceptanceWorker() {
    std::this_thread::sleep_for(std::chrono::seconds(15));
    return 0;
}
int runIncidentApplicationCheck() {
    try {
        std::vector<wchar_t> buf(32768);
        const auto len=GetModuleFileNameW(nullptr,buf.data(),static_cast<DWORD>(buf.size()));
        check(len && len<buf.size(),"Cannot identify fixture worker");
        const auto exe=fs::path(std::wstring(buf.data(),len)).u8string();
        const auto dir=fs::temp_directory_path()/("rs25-app-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
        check(fs::create_directory(dir),"Cannot create isolated workspace");
        for (const auto* name:{"rollback","lost-receipt","invalid","valid","final-rollback"}) scenario(dir/name,name,exe);
        fs::remove(dir);
        return 0;
    } catch(const std::exception& ex) {
        std::cerr<<"Desktop acceptance failed: "<<ex.what()<<std::endl;
        return 1;
    }
}
