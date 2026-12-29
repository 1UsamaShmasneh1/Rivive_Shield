// This executable uses the local P3 SQLite adapter and real transactions.
// Process, executor and verification observations are scripted test inputs.
#include "p3_draft.hpp"
#include <sqlite3.h>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace {
using namespace rivive::p3_draft;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

template<class T> T take(Result<T> result) {
    if (const auto* error = std::get_if<Error>(&result)) throw std::runtime_error(error->sanitizedMessage);
    return std::get<T>(std::move(result));
}
void check(bool valid, const char* reason) { if (!valid) throw std::runtime_error(reason); }

struct TestProcess final : OwnedDemoProcess {
    ProcessObservation running{};
    Result<ProcessObservation> observe() override { return running; }
    Result<ProcessIdentity> start(Deadline) override { throw std::logic_error("No live start in this test"); }
    Status forceStop(const ProcessIdentity&, Deadline) override { throw std::logic_error("No live stop in this test"); }
    Status requestGracefulStop(const ProcessIdentity&, Deadline) override { throw std::logic_error("No live stop"); }
};

void exercise(const fs::path& path, bool loseReceipt) {
    const SqliteConfiguration fresh{path.u8string(),0ms,SqliteOpenMode::InitializeNew};
    const SqliteConfiguration existing{path.u8string(),0ms,SqliteOpenMode::OpenExisting};
    const auto t = std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now()) - 1s;
    const ProcessIdentity old{"fixture",1,3,"before"}, newer{"fixture",2,4,"after"};
    const DatabaseCheck audit{CheckOutcome::Passed,CheckOutcome::Passed,true,t+1ms,"ok",old,"test-db"};
    const ProcessObservation exited{old,ProcessState::Exited,t,1u,false};
    TestProcess process;
    process.running = {newer,ProcessState::Running,t+10ms,{},false};
    UtcTime clock = t+10ms;
    const Now now = [&] {return clock;};
    const PlanPolicy policy({});
    DiagnosticAgent agent(policy,now);
    const DatabaseVerifier database;
    RecoveryVerifier verifier(process,database,{},now);
    const IncidentStateMachine machine;
    const auto drain = [](IncidentOrchestrator& core) {return core.processPending(1,SteadyTime::clock::now()+2s);};
    const auto later = t+20ms;
    const FlowKey flow{"127.0.0.1",51000,"127.0.0.1",8080};
    const VerificationBatch proof{"attempt-a",CheckOutcome::Passed,CheckOutcome::Passed,CheckOutcome::Passed,{
        {"db",audit.checkedAt,EvidenceKind::Database,audit},
        {"live",later,EvidenceKind::Process,ProcessObservation{newer,ProcessState::Running,later,{},false}},
        {"get",later,EvidenceKind::Http,HttpObservation{flow,1,HttpMethod::Get,HttpOutcome::Completed,200,1ms,
            later,false,ConnectionSnapshot{flow,later,later,newer,Attribution::SnapshotCandidate}}}}};
    const IncidentEvent close{"verify","incident",6,later,proof};
    {
        SqliteIncidentRepository store(fresh);
        RepairExecutor executor(process,store,policy,now);
        IncidentOrchestrator core(store,agent,executor,verifier,machine,now,8);
        take(core.reconcileAfterRestart());
        const auto send = [&](const char* key, Version revision, auto payload) {
            take(core.enqueue({key,"incident",revision,clock,payload}));
            check(take(drain(core)) == 1,"Missing event");
        };
        send("exit",0,Evidence{"exit",t,EvidenceKind::Process,exited});
        SqliteIncidentRepository second(existing);
        RepairExecutor other(process,second,policy,now);
        IncidentOrchestrator stale(second,agent,other,verifier,machine,now,8);
        take(stale.reconcileAfterRestart());
        send("audit",1,Evidence{"audit",audit.checkedAt,EvidenceKind::Database,audit});
        take(stale.enqueue({"stale","incident",1,clock,ControlEvent{ControlEventKind::BeginDiagnosis,{},"test"}}));
        const auto lost = drain(stale);
        check(std::holds_alternative<Error>(lost) && std::get<Error>(lost).code == ErrorCode::Stale &&
              !take(stale.view()).durable && take(stale.view()).repairsBlocked &&
              take(second.history(0,10)).size()==2,"Stale writer persisted an event");
        send("diagnose",2,ControlEvent{ControlEventKind::BeginDiagnosis,{},"test"});
        const RepairPlan plan{"start","incident",1,ActionId::StartStoppedOwnedTarget,old,
            {"exit","audit"},t+2ms,t+1min,"scripted start"};
        send("plan",3,DiagnosisResult{IncidentKind::ProcessExited,plan,
            {"fixture","RS25-R1",plan.evidenceRefs,t+2ms},"test"});
        send("accept",4,Approval{"a","start",1,"incident",4,ApprovalDecision::Approve,t+3ms,"test"});
        const auto before = take(second.load("incident"));
        check(before.recordVersion==7 && before.incident.revision==6 &&
              before.incident.status==IncidentStatus::Verifying && before.verifications.empty(),
              "Execution bypassed verification");
        clock = later;
        auto incomplete = close;
        std::get<VerificationBatch>(incomplete.payload).evidence.pop_back();
        take(core.enqueue(incomplete));
        check(std::holds_alternative<Error>(drain(core)) && take(second.load("incident")).recordVersion==7,
              "Flags without proof closed the incident");

        // Keep the second writer locked through the final save only. No schema modifications.
        sqlite3* raw = nullptr;
        const int rc = sqlite3_open_v2(path.u8string().c_str(),&raw,SQLITE_OPEN_READWRITE,nullptr);
        const std::unique_ptr<sqlite3,decltype(&sqlite3_close)> lock(raw,sqlite3_close);
        check(rc==SQLITE_OK && sqlite3_exec(raw,"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)==SQLITE_OK,"Lock failed");
        take(core.enqueue(close));
        const auto failed = drain(core);
        const auto view = take(core.view());
        check(std::holds_alternative<Error>(failed) && std::get<Error>(failed).code==ErrorCode::Busy &&
              !view.durable && view.repairsBlocked && view.current->incident.status==IncidentStatus::Verifying &&
              take(second.history(0,10)).size()==7,"Failed closure leaked recovery");
        check(sqlite3_exec(raw,"ROLLBACK",nullptr,nullptr,nullptr)==SQLITE_OK,"Lock not released");
        check(std::holds_alternative<Error>(drain(core)) && take(second.loadPending()).size()==1,
              "Failed closure was retried");
    }
    {
        // Simulate a lost response after a real commit. A rolled-back write
        // must fail this test rather than masquerade as a lost receipt.
        struct ClosingStore final : SqliteIncidentRepository {
            using SqliteIncidentRepository::SqliteIncidentRepository;
            bool discard = false;
            int writes = 0;
            Result<SaveReceipt> save(const IncidentRecord& record, Version expected) override {
                ++writes;
                auto result = SqliteIncidentRepository::save(record,expected);
                if (discard && std::holds_alternative<SaveReceipt>(result))
                    return Error{ErrorCode::OutcomeUncertain,"Test lost the commit reply"};
                return result;
            }
        } store(existing);
        store.discard = loseReceipt;
        RepairExecutor executor(process,store,policy,now);
        IncidentOrchestrator core(store,agent,executor,verifier,machine,now,8);
        take(core.reconcileAfterRestart());
        check(take(core.view()).current->incident.status==IncidentStatus::Verifying && !take(core.mayStartForSetup()) &&
              take(drain(core))==0,"Restart invented a closure");
        take(core.enqueue(close));
        const auto result = drain(core);
        const auto visible = take(core.view());
        if (loseReceipt) {
            check(std::holds_alternative<Error>(result) && std::get<Error>(result).code==ErrorCode::OutcomeUncertain &&
                  !visible.durable && visible.repairsBlocked && visible.current->incident.status==IncidentStatus::Verifying &&
                  std::holds_alternative<Error>(drain(core)) && store.writes==1,
                  "Reported or retried closure without a receipt");
        } else {
            check(take(result)==1 && visible.durable && visible.current->incident.status==IncidentStatus::Recovered,
                  "Verified closure missing");
        }
    }
    SqliteIncidentRepository reopened(existing);
    const auto final = take(reopened.load("incident"));
    check(final.recordVersion==8 && final.incident.status==IncidentStatus::Recovered &&
          final.attempts.size()==1 && final.executions.size()==1 && final.verifications.size()==1 &&
          take(reopened.history(0,10)).size()==8 && take(reopened.loadPending()).empty(),
          "Closure not durable after reopen");
    RepairExecutor executor(process,reopened,policy,now);
    IncidentOrchestrator restored(reopened,agent,executor,verifier,machine,now,8);
    take(restored.reconcileAfterRestart());
    take(restored.requestHistory(0,1));
    check(take(drain(restored))==1 && !take(restored.view()).current &&
          take(restored.view()).historyPage.at(0).incident.status==IncidentStatus::Recovered &&
          take(reopened.load("incident")).recordVersion==8,"History did not confirm closure after reopen");
}

// Drive the public proposal API and reopen the actual SQLite store for each starting state.
void manualStop(const fs::path& path, std::string_view scenario) {
    using S = IncidentStatus;
    const SqliteConfiguration existing{path.u8string(),0ms,SqliteOpenMode::OpenExisting};
    const auto t = std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now()) - 1s;
    UtcTime clock = t+50ms;
    const Now now = [&] { return clock; };
    const ProcessIdentity first{"manual-test",1,31,"first"}, second{"manual-test",2,32,"second"};
    const ProcessObservation live{first,ProcessState::Running,t+2ms,{},false};
    const ProcessObservation exit{first,ProcessState::Exited,t,1u,false};
    const FlowKey flow{"127.0.0.1",51000,"127.0.0.1",8080};
    const HttpObservation http{flow,1,HttpMethod::Get,HttpOutcome::Completed,503u,1ms,t,false,{}};
    const bool verifying = scenario=="verifying";
    const bool needsReview = scenario=="needs-review";
    const bool retired = scenario=="retired";
    const bool uncertain = scenario=="uncertain";
    const bool awaiting = scenario=="awaiting" || needsReview || verifying || retired || uncertain;
    const bool busy = scenario=="busy";
    const bool lost = scenario=="lost";
    const bool stale = scenario=="stale";
    const bool expired = scenario=="expired";
    const bool committed = !busy && !stale && !expired;

    struct Store final : SqliteIncidentRepository {
        using SqliteIncidentRepository::SqliteIncidentRepository;
        bool dropReply = false;
        Result<SaveReceipt> save(const IncidentRecord& next, Version prior) override {
            auto result = SqliteIncidentRepository::save(next,prior);
            if (dropReply && std::holds_alternative<SaveReceipt>(result))
                return Error{ErrorCode::OutcomeUncertain,"Test lost confirmed proposal receipt"};
            return result;
        }
    };
    TestProcess process;
    process.running = {second,ProcessState::Running,clock,{},false};
    PlanPolicy policy({});
    DiagnosticAgent agent(policy,now);
    DatabaseVerifier db;
    RecoveryVerifier verifier(process,db,{},now);
    IncidentStateMachine machine;
    IncidentRecord before{};
    {
        Store store(SqliteConfiguration{path.u8string(),0ms,SqliteOpenMode::InitializeNew});
        RepairExecutor executor(process,store,policy,now);
        IncidentOrchestrator core(store,agent,executor,verifier,machine,now,8);
        take(core.reconcileAfterRestart());
        auto drain = [&] { return core.processPending(1,SteadyTime::clock::now()+2s); };
        const auto send = [&](const EventId& key, auto payload) {
            const auto current = take(core.view()).current;
            take(core.enqueue({key,"incident",current?current->incident.revision:0,clock,payload}));
            check(take(drain())==1,"Setup event did not commit");
        };
        if (verifying) send("exit",Evidence{"exit",t,EvidenceKind::Process,exit});
        else {
            send("http",Evidence{"http",t,EvidenceKind::Http,http});
            send("process",Evidence{"process",live.observedAt,EvidenceKind::Process,live});
        }
        if (awaiting || scenario=="diagnosing")
            send("begin",ControlEvent{ControlEventKind::BeginDiagnosis,{},"begin"});
        if (awaiting) {
            const auto action = verifying?ActionId::StartStoppedOwnedTarget:ActionId::ForceStopOwnedTarget;
            const RepairPlan plan{"first-plan","incident",1,action,first,{verifying?"exit":"process"},t+9ms,t+5min,"prior plan"};
            send("original-plan",DiagnosisResult{verifying?IncidentKind::ProcessExited:IncidentKind::HttpErrorResponse,
                 plan,{"v1",verifying?"RS25-R1":"RS25-R2",plan.evidenceRefs,t+9ms},"test"});
            if (needsReview || verifying) {
                const auto rev = take(core.view()).current->incident.revision;
                send("yes",Approval{"yes",plan.id,plan.revision,"incident",rev,ApprovalDecision::Approve,clock,"operator"});
            }
        }
        if (verifying) {
            check(std::holds_alternative<Error>(core.proposeManualStop("incident",first,"old-target",clock+1min)),
                  "Superseded process was eligible for a proposal");
            clock += 1ms;
            send("fresh",Evidence{"fresh",process.running.observedAt,EvidenceKind::Process,process.running});
        }
        if (scenario=="out-of-order") {
            const ProcessObservation newer{second,ProcessState::Running,t+20ms,{},false};
            send("newer",Evidence{"newer",newer.observedAt,EvidenceKind::Process,newer});
            send("late-old",Evidence{"late-old",live.observedAt,EvidenceKind::Process,live});
            const auto original=take(store.load("incident"));
            check(std::holds_alternative<Error>(core.proposeManualStop("incident",first,"stale-target",clock+1min)),
                  "Late observation restored old target identity");
            SqliteIncidentRepository other(existing);
            check(take(other.load("incident")).recordVersion==original.recordVersion,"Stale target changed durable state");
            return;
        }
        if (retired || uncertain) {
            // Crash boundary: approval is durable, but its Prepared attempt has not been dispatched.
            auto pending=take(store.load("incident"));
            const auto& plan=pending.incident.plans.back();
            const Approval yes{"prepared-yes",plan.id,plan.revision,"incident",pending.incident.revision,
                               ApprovalDecision::Approve,clock,"operator"};
            pending.incident.approvals.push_back(yes);
            pending.attempts.push_back({"pending","incident",plan.id,plan.revision,yes.id,
                                        AttemptStatus::Prepared,clock,{}});
            pending.acceptedEventIds.push_back("prepare");
            ++pending.recordVersion;
            take(store.save(pending,pending.recordVersion-1));
            const RepairPlan replacement{"replacement","incident",plan.revision+1,ActionId::ForceStopOwnedTarget,first,
                                         {"process"},clock,clock+1min,"proposal"};
            const IncidentEvent request{"proposal","incident",pending.incident.revision,clock,
                ControlEvent{ControlEventKind::ManualStopProposal,replacement,"ManualStopProposal"}};
            check(std::holds_alternative<Error>(machine.apply(take(store.load("incident")),request)),
                  "An unterminated Prepared attempt allowed invalidation");
            if (uncertain) take(store.claimDispatch("incident","pending",pending.recordVersion,clock));
            take(core.reconcileAfterRestart());
            const auto reconciled=take(store.load("incident"));
            if (uncertain) {
                check(reconciled.incident.status==S::NeedsReview && reconciled.attempts.back().status==AttemptStatus::Uncertain &&
                      std::holds_alternative<Error>(core.proposeManualStop("incident",first,"no-replay",clock+1min)),
                      "Manual proposal accepted with an unresolved effect");
                SqliteIncidentRepository independent(existing);
                const auto unchanged=take(independent.load("incident"));
                check(unchanged.recordVersion==reconciled.recordVersion &&
                      unchanged.incident.plans.size()==1 && unchanged.attempts.size()==1 &&
                      unchanged.acceptedEventIds==reconciled.acceptedEventIds,"Unresolved proposal changed durable record");
                return;
            }
            check(reconciled.preparedTerminations.size()==1 && reconciled.preparedTerminations.back().attemptId=="pending" &&
                  reconciled.preparedTerminations.back().reasonCode=="ControllerRestart" && reconciled.incident.status==S::Diagnosing,
                  "Prepared retirement was not durably confirmed before new proposal");
        }
        before = take(store.load("incident"));
        const auto expectedSource = retired?S::Diagnosing:verifying?S::Verifying:needsReview?S::NeedsReview:awaiting?S::AwaitingApproval:
                                    scenario=="diagnosing"?S::Diagnosing:S::Detected;
        check(before.incident.status==expectedSource,"Test did not reach its advertised source");
        const auto& target = verifying?second:first;
        check(std::holds_alternative<Error>(core.proposeManualStop("incident",verifying?first:second,"wrong",clock+1min)),
              "Mismatched target accepted");
        if (!before.incident.plans.empty())
            check(std::holds_alternative<Error>(core.proposeManualStop("incident",target,"first-plan",clock+1min)),
                  "Reused plan identifier accepted");
        if (stale) {
            auto obs=live;
            obs.observedAt=clock;
            take(core.enqueue({"concurrent","incident",before.incident.revision,clock,
                Evidence{"concurrent",clock,EvidenceKind::Process,obs}}));
        }
        take(core.proposeManualStop("incident",target,"manual-plan",clock+1min));
        check(take(store.load("incident")).recordVersion==before.recordVersion,"Proposal wrote before owner processed it");
        if (stale) {check(take(drain())==1,"Competing event failed"); before=take(store.load("incident"));}
        if (expired) clock+=2min;
        sqlite3* raw = nullptr;
        if (busy) check(sqlite3_open_v2(path.u8string().c_str(),&raw,SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK,"Lock open");
        const std::unique_ptr<sqlite3,decltype(&sqlite3_close)> lock(raw,sqlite3_close);
        if (busy) check(sqlite3_exec(raw,"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)==SQLITE_OK,"Acquire lock");
        store.dropReply=lost;
        auto result=drain();
        if (busy || lost || stale || expired) {
            const auto* failure=std::get_if<Error>(&result);
            const auto expected=busy?ErrorCode::Busy:lost?ErrorCode::OutcomeUncertain:stale?ErrorCode::Stale:ErrorCode::Expired;
            check(failure && failure->code==expected,"Unexpected proposal failure classification");
            const auto view=take(core.view());
            check(view.current && view.current->recordVersion==before.recordVersion,"Unconfirmed proposal was published");
            if(busy || lost) check(!view.durable && view.repairsBlocked,"Unconfirmed save did not block repairs");
        } else {
            check(take(std::move(result))==1,"Proposal not committed");
            const auto r=take(store.load("incident"));
            if (!before.incident.plans.empty()) {
                const auto& old=before.incident.plans.back();
                take(core.enqueue({"old-approval","incident",r.incident.revision,clock,
                     Approval{"stale",old.id,old.revision,"incident",r.incident.revision,ApprovalDecision::Approve,clock,"operator"}}));
                check(std::holds_alternative<Error>(drain()),"Old plan remained actionable");
            }
            take(core.enqueue({"premature","incident",r.incident.revision,clock,
                 Approval{"premature","manual-plan",r.incident.plans.back().revision,"incident",
                          r.incident.revision,ApprovalDecision::Approve,clock,"operator"}}));
            check(std::holds_alternative<Error>(drain()),"Proposal could be directly approved without a new diagnosis");
        }
    }
    SqliteIncidentRepository reopened(existing);
    const auto after=take(reopened.load("incident"));
    const auto increment=committed?1u:0u;
    check(after.recordVersion==before.recordVersion+increment && after.incident.revision==before.incident.revision+increment &&
          after.incident.status==(committed?S::Diagnosing:before.incident.status) &&
          after.incident.plans.size()==before.incident.plans.size()+increment &&
          after.incident.approvals.size()==before.incident.approvals.size() && after.attempts.size()==before.attempts.size() &&
          after.executions.size()==before.executions.size() && after.incident.ruleAudits.size()==before.incident.ruleAudits.size() &&
          after.acceptedEventIds.size()==before.acceptedEventIds.size()+increment &&
          take(reopened.history(0,32)).size()==after.recordVersion,"Reopened record or history mismatch");
    if (committed) {
        const auto& proposal=after.incident.plans.back();
        check(after.acceptedEventIds.back()=="manual-manual-plan" && proposal.id=="manual-plan" &&
              proposal.action==ActionId::ForceStopOwnedTarget && proposal.expectedProcess.generation==(verifying?2u:1u) &&
              proposal.evidenceRefs==std::vector<EvidenceId>{verifying?"fresh":"process"} &&
              proposal.revision==(before.incident.plans.empty()?1:before.incident.plans.back().revision+1),
              "Wrong persisted proposal or accepted event");
    }
    if (scenario=="fresh-approval") {
        RepairExecutor executor(process,reopened,policy,now);
        IncidentOrchestrator restored(reopened,agent,executor,verifier,machine,now,8);
        take(restored.reconcileAfterRestart());
        const auto submit=[&](const EventId& id, auto payload) {
            const auto revision=take(restored.view()).current->incident.revision;
            take(restored.enqueue({id,"incident",revision,clock,payload}));
            check(take(restored.processPending(1,SteadyTime::clock::now()+2s))==1,"Fresh decision failed");
        };
        const RepairPlan fresh{"new-diagnosed-plan","incident",after.incident.plans.back().revision+1,
            ActionId::ForceStopOwnedTarget,first,{"process"},clock,clock+1min,"new diagnosis"};
        submit("fresh-plan",DiagnosisResult{after.incident.kind,fresh,{"v1","RS25-R2",fresh.evidenceRefs,clock},"new plan"});
        const auto waiting=take(reopened.load("incident"));
        check(waiting.incident.status==S::AwaitingApproval && waiting.attempts.empty() && waiting.incident.approvals.empty(),
              "Fresh plan obtained authority without explicit approval");
        submit("fresh-approval",Approval{"fresh",fresh.id,fresh.revision,"incident",waiting.incident.revision,
                                         ApprovalDecision::Approve,clock,"operator"});
        SqliteIncidentRepository reader(existing);
        const auto finished=take(reader.load("incident"));
        check(finished.attempts.size()==1 && finished.attempts.back().dispatchClaimedAt &&
              finished.attempts.back().planId==fresh.id && finished.attempts.back().approvalId=="fresh" &&
              finished.incident.status==S::NeedsReview && finished.executions.size()==1,
              "Fresh approval did not produce exactly one claim for the new plan");
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc==3 && std::string_view(argv[1])=="manual") {
            const auto dir = fs::temp_directory_path()/("rs17-manual-"+std::to_string(SteadyTime::clock::now().time_since_epoch().count()));
            check(fs::create_directory(dir),"Temporary database folder unavailable");
            manualStop(dir/"incident.sqlite",argv[2]);
            fs::remove(dir/"incident.sqlite");
            fs::remove(dir);
            std::cout << "PASS manual proposal " << argv[2] << '\n';
            return 0;
        }
        const bool loseReceipt = argc==2 && std::string_view(argv[1])=="lost-receipt";
        if (argc!=1 && !loseReceipt) return 2;
        const auto dir = fs::temp_directory_path()/("rs18-closure-"+std::to_string(SteadyTime::clock::now().time_since_epoch().count()));
        check(fs::create_directory(dir),"Temporary database folder unavailable");
        exercise(dir/"incident.sqlite",loseReceipt);
        fs::remove(dir/"incident.sqlite");
        fs::remove(dir);
        std::cout << "PASS SQLite CAS, blocked final write, reopen Verifying, scripted verification, "
                  << (loseReceipt ? "lost final receipt, history confirmed on reopen" : "durable closure") << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
