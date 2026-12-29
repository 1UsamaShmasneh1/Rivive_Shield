#include "p3_draft.hpp"
#include <chrono>
#include "Schema.h"
#include <sqlite3.h>
#include <memory>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

using namespace rivive::p3_draft;
using namespace std::chrono_literals;
using S = IncidentStatus;
using A = ActionId;

const std::map<std::string, S> statuses = {
    {"Detected", S::Detected}, {"Diagnosing", S::Diagnosing}, {"AwaitingApproval", S::AwaitingApproval},
    {"Executing", S::Executing}, {"Verifying", S::Verifying}, {"NeedsReview", S::NeedsReview},
    {"Recovered", S::Recovered}, {"Declined", S::Declined}, {"Unresolved", S::Unresolved}
};
UtcTime at(int ms) { return UtcTime{std::chrono::milliseconds{ms}}; }
const ProcessIdentity original{"session",1,31,"first"}, nextGeneration{"session",2,32,"second"};
const ProcessObservation running{original,ProcessState::Running,at(10),{},false};
const ProcessObservation stopped{original,ProcessState::Exited,at(20),0u,true};
const ProcessObservation started{nextGeneration,ProcessState::Running,at(45),{},false};
const DatabaseCheck audit{CheckOutcome::Passed,CheckOutcome::Passed,true,at(22),"db ok",original,"booking"};
struct Sample { IncidentRecord record; IncidentEvent event; };

Sample sample(S source, const std::string& name) {
    Sample s{};
    auto& r = s.record;
    auto& i = r.incident;
    i.id = "incident"; i.revision = 9; i.kind = IncidentKind::HttpErrorResponse;
    i.status = source; i.detectedAt = at(1); r.recordVersion = 12;
    s.event = {"new-event",i.id,i.revision,at(70),ControlEvent{}};
    auto& data = s.event.payload;
    const RepairPlan stop{"stop",i.id,1,A::ForceStopOwnedTarget,original,{"process"},at(25),at(100),"stop"};
    const RepairPlan start{"start",i.id,2,A::StartStoppedOwnedTarget,original,{"stopped","db"},at(30),at(110),"start"};
    const Evidence proc{"process",at(10),EvidenceKind::Process,running};
    const Evidence exit{"stopped",at(20),EvidenceKind::Process,stopped};
    const Evidence db{"db",at(22),EvidenceKind::Database,audit};
    const RepairAttempt stopAttempt{"attempt",i.id,stop.id,stop.revision,"yes",AttemptStatus::Dispatching,at(32),at(34)};
    const ExecutionResult stopResult{"attempt",ExecutionOutcome::Applied,stopped,{},at(20)};
    if (name=="BeginDiagnosis" || name=="PlanInvalidated") {
        data=ControlEvent{name=="BeginDiagnosis"?ControlEventKind::BeginDiagnosis:ControlEventKind::PlanInvalidated,{},name};
        if (name=="PlanInvalidated") i.plans.push_back(stop);
    } else if (name=="AppendObservation") {
        data=proc;
    } else if (name=="ManualStopProposal") {
        i.evidence={proc};
        auto proposal=stop;
        if(source==S::AwaitingApproval) {i.plans={stop}; proposal.id="replacement"; ++proposal.revision;}
        data=ControlEvent{ControlEventKind::ManualStopProposal,proposal,name};
    } else if (name=="PlanReady" || name=="NoPlan" || name=="StartPlanReady") {
        if (name=="StartPlanReady") {
            i.evidence={exit,db}; i.plans={stop}; r.executions={stopResult};
            auto prior=stopAttempt; prior.preparedAt=at(11); prior.dispatchClaimedAt=at(12); prior.status=AttemptStatus::Succeeded;
            r.attempts={prior};
            data=DiagnosisResult{i.kind,start,{"v1","RS25-R2",start.evidenceRefs,at(30)},"follow-up"};
        } else {
            i.evidence={proc};
            data=DiagnosisResult{i.kind,name=="NoPlan"?std::nullopt:std::optional<RepairPlan>{stop},
                                 {"v1","RS25-R2",stop.evidenceRefs,at(25)},"diagnosis"};
        }
    } else if (name=="Approve" || name=="Reject") {
        i.plans={stop}; i.evidence={proc};
        data=Approval{"yes",stop.id,stop.revision,i.id,i.revision,
                      name=="Approve"?ApprovalDecision::Approve:ApprovalDecision::Reject,at(32),"operator"};
    } else if(name=="StopConfirmed" || name=="StartConfirmed" || name=="ActionFailed" || name=="ActionUncertain") {
        const auto& plan=name=="StartConfirmed"?start:stop;
        i.plans={plan}; i.evidence=name=="StartConfirmed"?std::vector<Evidence>{exit,db}:std::vector<Evidence>{proc};
        auto a=stopAttempt; a.planId=plan.id; a.planRevision=plan.revision; r.attempts={a};
        i.approvals={{"yes",plan.id,plan.revision,i.id,8,ApprovalDecision::Approve,at(31),"operator"}};
        auto observation=name=="StartConfirmed"?started:stopped;
        observation.observedAt=at(45);
        if(name=="ActionFailed" || name=="ActionUncertain")
            data=ExecutionResult{a.id,name=="ActionFailed"?ExecutionOutcome::KnownFailure:ExecutionOutcome::Uncertain,
                                 {},Error{name=="ActionFailed"?ErrorCode::NotFound:ErrorCode::OutcomeUncertain,"fixture"},at(46)};
        else data=ExecutionResult{a.id,ExecutionOutcome::Applied,observation,{},at(46)};
    } else if(name=="VerificationPassed" || name=="VerificationIncomplete") {
        i.evidence={exit,db}; i.plans={start};
        i.approvals={{"yes",start.id,start.revision,i.id,7,ApprovalDecision::Approve,at(31),"operator"}};
        r.attempts={{"attempt",i.id,start.id,start.revision,"yes",AttemptStatus::Succeeded,at(32),at(34)}};
        r.executions={{"attempt",ExecutionOutcome::Applied,started,{},at(46)}};
        const FlowKey flow{"127.0.0.1",51000,"127.0.0.1",8080};
        auto fresh=started; fresh.observedAt=at(60);
        const HttpObservation get{flow,1,HttpMethod::Get,HttpOutcome::Completed,200u,1ms,at(61),false,
                                  ConnectionSnapshot{flow,at(59),at(60),nextGeneration,Attribution::SnapshotCandidate}};
        data=VerificationBatch{"attempt",CheckOutcome::Passed,CheckOutcome::Passed,
            name=="VerificationPassed"?CheckOutcome::Passed:CheckOutcome::NotRun,
            {db,{"live",at(60),EvidenceKind::Process,fresh},{"get",at(61),EvidenceKind::Http,get}}};
    } else throw std::runtime_error("Unknown mapped event "+name);
    return s;
}

void removePrerequisite(Sample& s, const std::string& name) {
    auto& r=s.record; auto& data=s.event.payload;
    if(name=="BeginDiagnosis" || name=="NoPlan" || name=="PlanInvalidated") {
        const auto status=name=="PlanInvalidated"?AttemptStatus::Prepared:AttemptStatus::Dispatching;
        r.attempts.push_back({"busy",r.incident.id,"stop",1,"yes",status,at(10),
            status==AttemptStatus::Prepared?std::nullopt:std::optional<UtcTime>{at(12)}});
    } else if(name=="AppendObservation") r.incident.evidence.push_back(std::get<Evidence>(data));
    else if(name=="ManualStopProposal") std::get<ControlEvent>(data).proposedPlan->expectedProcess.generation++;
    else if(name=="PlanReady") std::get<DiagnosisResult>(data).proposedPlan->expectedProcess.generation++;
    else if(name=="StartPlanReady") std::get<DatabaseCheck>(r.incident.evidence.back().observation).integrity=CheckOutcome::Failed;
    else if(name=="Reject" || name=="Approve") ++std::get<Approval>(data).planRevision;
    else if(name=="VerificationPassed") std::get<VerificationBatch>(data).evidence.pop_back();
    else if(name=="VerificationIncomplete") std::get<VerificationBatch>(data).attemptId="other";
    else std::get<ExecutionResult>(data).attemptId="other";
}

int main() {
    // Read the reviewed policy as the oracle. Exercise the compiled product state machine independently.
    sqlite3* raw=nullptr;
    if(sqlite3_open(":memory:",&raw)!=SQLITE_OK) return 2;
    const std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    constexpr char query[]=R"sql(
        SELECT s.value,e.key,COALESCE(t.value->>'target','REJECT')
        FROM json_each(?1,'$.states') AS s CROSS JOIN json_each(?1,'$.event_mapping') AS e
        LEFT JOIN json_each(?1,'$.transitions') AS t
        ON t.value->>'source'=s.value AND t.value->>'event'=e.key
    )sql";
    sqlite3_stmt* statement=nullptr;
    if(sqlite3_prepare_v2(raw,query,-1,&statement,nullptr)!=SQLITE_OK) return 2;
    const std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> rows(statement,sqlite3_finalize);
    if(sqlite3_bind_text(statement,1,rs25TransitionPolicy,-1,SQLITE_STATIC)!=SQLITE_OK) return 2;
    const auto field=[&](int col){return std::string(reinterpret_cast<const char*>(sqlite3_column_text(statement,col)));};
    IncidentStateMachine machine;
    unsigned listed=0,rejected=0,guards=0,closed=0,failures=0;
    std::set<std::pair<S,std::string>> pairs;
    unsigned stale=0;
    int result=SQLITE_OK;
    while((result=sqlite3_step(statement))==SQLITE_ROW) {
        const auto from=field(0), event=field(1), target=field(2);
        const S src=statuses.at(from);
        if(!pairs.emplace(src,event).second) throw std::runtime_error("Duplicate state/event pair");
        auto s=sample(src,event);
        const auto actual=machine.apply(s.record,s.event);
        const auto* got=std::get_if<Transition>(&actual);
        const bool positive=target!="REJECT";
        const auto* rejection=std::get_if<Error>(&actual);
        bool ok=rejection && rejection->code==ErrorCode::Conflict;
        if(positive) {
            const bool prepare=event=="Approve";
            ok=(!prepare || statuses.at(target)==S::Executing) && got && got->from==src && got->to==(prepare?src:statuses.at(target)) &&
               got->reason==(prepare?"Prepare":event) && got->nextRevision==s.record.incident.revision+(prepare?0u:1u);
            if(ok) ++listed;
        } else if(ok) {
            ++rejected;
            if(src==S::Recovered||src==S::Declined||src==S::Unresolved) ++closed;
        }
        std::cout<<(ok?"PASS ":"FAIL ")<<from<<" "<<event<<" "<<target<<"\n";
        if(!ok) {
            ++failures;
            std::cerr<<"expected "<<target<<" from "<<from<<" on "<<event<<", actual ";
            if(got) std::cerr<<got->reason<<" to status "<<static_cast<int>(got->to)<<" revision "<<got->nextRevision;
            else std::cerr<<rejection->sanitizedMessage;
            std::cerr<<"\n";
        }
        if(positive) {
            auto old=s.event;
            --old.expectedRevision;
            const auto outdated=machine.apply(s.record,old);
            const auto* error=std::get_if<Error>(&outdated);
            if(error && error->code==ErrorCode::Stale) ++stale;
            else { ++failures; std::cout<<"FAIL stale "<<from<<" "<<event<<"\n"; }
            removePrerequisite(s,event);
            const bool denied=std::holds_alternative<Error>(machine.apply(s.record,s.event));
            std::cout<<(denied?"PASS guard ":"FAIL guard ")<<from<<" "<<event<<"\n";
            if(denied) ++guards; else ++failures;
        }
    }
    auto contradictory=sample(S::Executing,"ActionFailed");
    std::get<ExecutionResult>(contradictory.event.payload).failure=Error{ErrorCode::OutcomeUncertain,"lost reply"};
    if (!std::holds_alternative<Error>(machine.apply(contradictory.record,contradictory.event))) {
        ++failures;
        std::cerr<<"FAIL uncertain error accepted as known failure\n";
    } else std::cout<<"PASS uncertain error cannot establish known failure\n";
    std::cout<<"Listed decisions "<<listed<<"/24 (Approve is pre-claim), unlisted rejections "<<rejected
             <<"/111, closed rejections "<<closed<<"/45, listed guard negatives "<<guards<<"/24, stale revisions "<<stale<<"/24, distinct pairs "<<pairs.size()<<"/135\n";
    return result!=SQLITE_DONE || failures || listed!=24 || rejected!=111 || closed!=45 || guards!=24 || stale!=24 || pairs.size()!=135;
}
