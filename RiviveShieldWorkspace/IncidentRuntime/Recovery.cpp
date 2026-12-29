#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <array>
#include <cstring>
#include "p3_draft.hpp"
#include "PostClaimRevalidation.h"
#include <sqlite3.h>
#include <memory>
#include <algorithm>
#include <filesystem>

namespace rivive::p3_draft {
DiagnosticAgent::DiagnosticAgent(const PlanPolicy& policy, Now now) : policy_(policy), now_(std::move(now)) {}
RepairExecutor::RepairExecutor(OwnedDemoProcess& target, IncidentRepository& repository, const PlanPolicy& policy, Now now)
    : target_(target), repository_(repository), policy_(policy), now_(std::move(now)) {}
RecoveryVerifier::RecoveryVerifier(OwnedDemoProcess& target, const DatabaseVerifier& database,
                                   TargetConfiguration configuration, Now now)
    : target_(target), database_(database), configuration_(std::move(configuration)), now_(std::move(now)) {}

Result<ExecutionResult> RepairExecutor::executeOnce(const PlanId& pid, const ApprovalId& approvalId,
    const AttemptId& aid, const IncidentId& id, Deadline deadline) {
    std::unique_lock<std::mutex> lock(executionMutex_,std::try_to_lock);
    if (!lock || SteadyTime::clock::now() >= deadline) return Error{ErrorCode::Busy,"Executor unavailable"};
    auto before = repository_.load(id);
    if (const auto* e = std::get_if<Error>(&before)) return *e;
    const auto& prior = std::get<IncidentRecord>(before);
    const auto& i = prior.incident;
    if (i.status != IncidentStatus::AwaitingApproval || i.plans.empty() || i.approvals.empty() ||
        prior.attempts.empty() || prior.attempts.back().status != AttemptStatus::Prepared ||
        prior.attempts.back().id != aid || prior.attempts.back().planId != pid ||
        prior.attempts.back().approvalId != approvalId || i.plans.back().id != pid ||
        i.approvals.back().id != approvalId ||
        std::any_of(prior.preparedTerminations.begin(), prior.preparedTerminations.end(),
            [&](const auto& t){return t.attemptId==aid;}))
        return Error{ErrorCode::Conflict,"No current unclaimed approved attempt"};
    const auto live = target_.observe();
    if (const auto* e = std::get_if<Error>(&live)) return *e;
    const auto& plan = i.plans.back();
    const auto gate = policy_.revalidate(plan,i.approvals.back(),i,std::get<ProcessObservation>(live),now_());
    if (const auto* e = std::get_if<Error>(&gate)) return *e;
    if (SteadyTime::clock::now()>=deadline) return Error{ErrorCode::Expired,"Expired before claim"};
    auto claimed = repository_.claimDispatch(id,aid,prior.recordVersion,now_());
    if (const auto* e = std::get_if<Error>(&claimed)) return *e;
    const auto& receipt = std::get<DispatchReceipt>(claimed);
    const auto after = repository_.load(id);
    const auto* stored = std::get_if<IncidentRecord>(&after);
    const auto observation = target_.observe();
    const auto* p = std::get_if<ProcessObservation>(&observation);
    const Error interrupted{ErrorCode::OutcomeUncertain,"Claim persisted but final validation unavailable"};
    if (!stored || !p || receipt.recordVersion != prior.recordVersion+1) return interrupted;
    const auto report = rs25::revalidateAfterConfirmedClaim({
        {stored->incident,stored->recordVersion,i.revision,stored->attempts,true},aid,pid,plan.revision,
        approvalId,{receipt,true},{*p,true},now_()});
    if (!report.valid || report.validatedAction != plan.action || !report.validatedTarget)
        return interrupted;
    // Claim I/O may outlast the evidence window even while the plan is valid.
    // Match the committed plan and decision to the immutable approval snapshot
    // at dispatch time. Never retire or replay a claim if this check fails.
    if (std::holds_alternative<Error>(policy_.revalidate(stored->incident.plans.back(),
            stored->incident.approvals.back(),i,*p,now_())) ||
        SteadyTime::clock::now() >= deadline) return interrupted;
    std::optional<Error> failure;
    const bool stopping = plan.action == ActionId::ForceStopOwnedTarget;
    const auto& priorTarget = *report.validatedTarget;
    auto expected = priorTarget;
    if (stopping) {
        const auto stopped = target_.forceStop(*report.validatedTarget,deadline);
        if (const auto* e = std::get_if<Error>(&stopped)) failure = *e;
    } else {
        const auto started = target_.start(deadline);
        if (const auto* e = std::get_if<Error>(&started)) failure = *e;
        else expected = std::get<ProcessIdentity>(started);
    }
    const auto observed = target_.observe();
    const auto* result = std::get_if<ProcessObservation>(&observed);
    const auto finished = now_();
    const bool current = result && result->observedAt >= receipt.claimedAt && result->observedAt <= finished &&
        result->identity.controllerSessionId == priorTarget.controllerSessionId;
    // In the Windows adapter NotFound only precedes CreateProcessW. The old
    // handle has been released, but the session and generation must be unchanged.
    // A contradictory read or a lost launch reply cannot prove non-execution.
    if (!stopping && failure && failure->code == ErrorCode::NotFound && current &&
        result->state == ProcessState::NotStarted && result->identity.generation == priorTarget.generation &&
        !result->identity.processId && result->identity.creationToken.empty() && !result->exitCode)
        return ExecutionResult{aid, ExecutionOutcome::KnownFailure, {}, *failure, finished};
    if (failure || !current || !expected.processId || expected.creationToken.empty() ||
        result->identity.controllerSessionId != expected.controllerSessionId ||
        result->identity.generation != expected.generation || result->identity.processId != expected.processId ||
        result->identity.creationToken != expected.creationToken ||
        (stopping ? (result->state != ProcessState::Exited || !result->controllerRequestedStop) :
            (result->state != ProcessState::Running || result->controllerRequestedStop || result->exitCode ||
             expected.generation <= priorTarget.generation || expected.creationToken == priorTarget.creationToken)))
        return ExecutionResult{aid, ExecutionOutcome::Uncertain, {},
            failure.value_or(Error{ErrorCode::OutcomeUncertain, "Process result could not be confirmed"}), finished};
    return ExecutionResult{aid,ExecutionOutcome::Applied,*result,{},finished};
}

// The caller supplies the configured local booking path and the observed stop.
Result<DatabaseCheck> DatabaseVerifier::check(const std::string& path,const ProcessObservation& stopped,
                                              Deadline deadline) const {
    const auto expired = [&]{ return SteadyTime::clock::now() >= deadline; };
    const auto utc = []{ return std::chrono::time_point_cast<std::chrono::milliseconds>(
                             std::chrono::system_clock::now()); };
    const Error timeout{ErrorCode::Expired,"Database verification deadline reached"};
    const Error unavailable{ErrorCode::StorageUnavailable,"Existing SQLite snapshot unavailable"};
    const Error uncertain{ErrorCode::OutcomeUncertain,"Cannot confirm a stable stopped snapshot"};
    const auto& identity = stopped.identity;
    if (expired()) return timeout;
    if (stopped.state != ProcessState::Exited || !stopped.controllerRequestedStop ||
        identity.controllerSessionId.empty() || identity.creationToken.empty() ||
        !identity.generation || !identity.processId || stopped.observedAt <= UtcTime{} ||
        stopped.observedAt > utc())
        return Error{ErrorCode::Conflict,"No confirmed owned stop"};
    if (path.empty() || path.find('\0') != std::string::npos || path.find(':',2) != std::string::npos)
        return unavailable;
    std::filesystem::path file;
    try { file = std::filesystem::u8path(path); }
    catch (const std::exception&) { return unavailable; }
    if (!file.is_absolute() || file.root_name().native().size()!=2 || file.native()[1]!=L':' ||
        file.filename().empty() || file.lexically_normal()!=file ||
        GetDriveTypeW(file.root_path().c_str())!=DRIVE_FIXED) return unavailable;

    // Retain only read sharing until SQLite closes. Existing write handles conflict,
    // and a new SQLite writer cannot open the main file during either check.
    const auto release = [](HANDLE h) { if (h && h!=INVALID_HANDLE_VALUE) CloseHandle(h); };
    using Pin = std::unique_ptr<void,decltype(release)>;
    std::array<Pin,4> pins{Pin(nullptr,release),Pin(nullptr,release),Pin(nullptr,release),Pin(nullptr,release)};
    const std::array<const wchar_t*,4> suffixes{L"",L"-wal",L"-shm",L"-journal"};
    std::array<LONGLONG,4> sizes{};
    for (std::size_t i=0; i<pins.size(); ++i) {
        if (expired()) return timeout;
        const auto name = file.native()+suffixes[i];
        HANDLE h = CreateFileW(name.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if (h==INVALID_HANDLE_VALUE) {
            const auto error=GetLastError();
            if (i && error==ERROR_FILE_NOT_FOUND) continue;
            if (!i && (error==ERROR_PATH_NOT_FOUND || error==ERROR_FILE_NOT_FOUND)) return unavailable;
            return uncertain;
        }
        pins[i].reset(h);
        BY_HANDLE_FILE_INFORMATION info{};
        LARGE_INTEGER length{};
        if (!GetFileInformationByHandle(h,&info) || info.nNumberOfLinks!=1 ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            !GetFileSizeEx(h,&length)) return uncertain;
        sizes[i]=length.QuadPart;
    }
    std::array<unsigned char,100> header{};
    DWORD n=0;
    if (sizes[0]<100 || !ReadFile(pins[0].get(),header.data(),static_cast<DWORD>(header.size()),&n,nullptr) ||
        n!=header.size() || std::memcmp(header.data(),"SQLite format 3",16)!=0) return unavailable;
    // Do not let a read-only SQLite open bootstrap missing WAL sidecars or recover a hot journal.
    const bool walMode=header[18]==2 && header[19]==2;
    if ((!walMode && (header[18]!=1 || header[19]!=1)) ||
        walMode!=static_cast<bool>(pins[1]) || walMode!=static_cast<bool>(pins[2]) ||
        sizes[3]!=0 || (walMode && (sizes[2]<32768 || (sizes[1]>0 && sizes[1]<32)))) return uncertain;

    sqlite3* raw=nullptr;
    const int rc=sqlite3_open_v2(path.c_str(),&raw,SQLITE_OPEN_READONLY|SQLITE_OPEN_PRIVATECACHE,nullptr);
    const std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    if (rc!=SQLITE_OK || sqlite3_db_readonly(raw,"main")!=1) return unavailable;
    sqlite3_progress_handler(raw,100,[](void* p)->int {
        return SteadyTime::clock::now() >= *static_cast<Deadline*>(p) ? 1 : 0;
    },&deadline);
    if (expired()) return timeout;
    if (sqlite3_exec(raw,"PRAGMA query_only=ON; PRAGMA temp_store=MEMORY; BEGIN;",nullptr,nullptr,nullptr)!=SQLITE_OK)
        return uncertain;
    const auto inspect=[&](const char* query, bool integrity) {
        sqlite3_stmt* s=nullptr;
        const auto prepared=sqlite3_prepare_v2(raw,query,-1,&s,nullptr);
        const std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(s,sqlite3_finalize);
        if (prepared!=SQLITE_OK || !s || expired()) return CheckOutcome::Inconclusive;
        unsigned rows=0;
        bool ok=true;
        for (;;) {
            if (expired()) return CheckOutcome::Inconclusive;
            const int step=sqlite3_step(s);
            if (step==SQLITE_DONE) break;
            if (step!=SQLITE_ROW) return CheckOutcome::Inconclusive;
            ++rows;
            if (integrity) {
                const auto* value=sqlite3_column_text(s,0);
                if (!value || sqlite3_column_bytes(s,0)!=2 || std::memcmp(value,"ok",2)!=0) ok=false;
            }
        }
        if (integrity && !rows) return CheckOutcome::Inconclusive;
        return (integrity ? (rows==1 && ok) : rows==0) ? CheckOutcome::Passed : CheckOutcome::Failed;
    };
    const auto integrity=inspect("PRAGMA main.integrity_check",true);
    const auto fk=inspect("PRAGMA main.foreign_key_check",false);
    if (expired()) return timeout;
    if (integrity==CheckOutcome::Inconclusive || fk==CheckOutcome::Inconclusive ||
        sqlite3_exec(raw,"ROLLBACK",nullptr,nullptr,nullptr)!=SQLITE_OK) return uncertain;
    if (expired()) return timeout;
    const auto detail = integrity==CheckOutcome::Failed ? "SQLite integrity failed" :
        fk==CheckOutcome::Failed ? "SQLite foreign keys failed" : "SQLite structural checks only";
    return DatabaseCheck{integrity,fk,true,utc(),detail,identity,path};
}

Result<VerificationBatch> RecoveryVerifier::verify(const RepairPlan& plan,const RepairAttempt& attempt,
    const ExecutionResult& execution,const DatabaseCheck& db,const std::vector<Evidence>& later,Deadline deadline) const {
    using Outcome = CheckOutcome;
    const auto expired = [&]{ return SteadyTime::clock::now()>=deadline; };
    const Error timeout{ErrorCode::Expired,"Recovery verification deadline reached"};
    const Error invalid{ErrorCode::Conflict,"No matching confirmed start"};
    const auto valid=[](const ProcessIdentity& a) {
        return !a.controllerSessionId.empty() && a.generation && a.processId && !a.creationToken.empty();
    };
    const auto same=[](const ProcessIdentity& a,const ProcessIdentity& b) {
        return a.controllerSessionId==b.controllerSessionId && a.generation==b.generation &&
            a.processId==b.processId && a.creationToken==b.creationToken;
    };
    if (expired()) return timeout;
    if (plan.action!=ActionId::StartStoppedOwnedTarget || plan.id.empty() || !plan.revision ||
        plan.incidentId.empty() || attempt.id.empty() || attempt.approvalId.empty() ||
        attempt.id!=execution.attemptId || attempt.status!=AttemptStatus::Succeeded ||
        attempt.planId!=plan.id || attempt.planRevision!=plan.revision || attempt.incidentId!=plan.incidentId ||
        !attempt.dispatchClaimedAt || attempt.preparedAt<plan.createdAt ||
        *attempt.dispatchClaimedAt<attempt.preparedAt || *attempt.dispatchClaimedAt>=plan.expiresAt ||
        execution.outcome!=ExecutionOutcome::Applied || execution.failure || !execution.resultingProcess ||
        execution.finishedAt>now_()) return invalid;
    const auto& old=plan.expectedProcess;
    const auto& started=*execution.resultingProcess;
    const auto& fresh=started.identity;
    if (!valid(old) || !valid(fresh) || started.state!=ProcessState::Running ||
        started.controllerRequestedStop || started.exitCode || fresh.generation<=old.generation ||
        fresh.controllerSessionId!=old.controllerSessionId || fresh.creationToken==old.creationToken ||
        started.observedAt<*attempt.dispatchClaimedAt || started.observedAt>execution.finishedAt) return invalid;

    VerificationBatch result{attempt.id,Outcome::Inconclusive,Outcome::Inconclusive,Outcome::NotRun,{}};
    // A stopped snapshot belongs to the previous generation. Never check a running writer.
    const bool bound=plan.evidenceRefs.size()==2 && !plan.evidenceRefs[0].empty() &&
        !plan.evidenceRefs[1].empty() && plan.evidenceRefs[0]!=plan.evidenceRefs[1] &&
        !configuration_.bookingDatabasePath.empty() && db.configuredDatabaseKey==configuration_.bookingDatabasePath &&
        same(db.checkedGeneration,old) && db.checkedAt>UtcTime{} && db.checkedAt<=plan.createdAt;
    const auto processKey="live-"+attempt.id;
    const auto databaseKey="db-"+attempt.id;
    if (bound) {
        if (db.writersConfirmedStopped && db.foreignKeys==Outcome::Passed && db.integrity==Outcome::Passed)
            result.databaseCheck=Outcome::Passed;
        else if (db.integrity==Outcome::Failed || db.foreignKeys==Outcome::Failed)
            result.databaseCheck=Outcome::Failed;
        result.evidence.push_back({databaseKey,db.checkedAt,EvidenceKind::Database,db});
    }
    const auto observed=target_.observe();
    const auto* p=std::get_if<ProcessObservation>(&observed);
    if (expired()) return timeout;
    if (p && same(p->identity,fresh) && p->state==ProcessState::Running && !p->controllerRequestedStop &&
        !p->exitCode && p->observedAt>execution.finishedAt && p->observedAt<=now_()) {
        result.processCheck=Outcome::Passed;
        result.evidence.push_back({processKey,p->observedAt,EvidenceKind::Process,*p});
    }
    if (later.empty()) return result;
    result.functionalCheck=Outcome::Inconclusive;
    if (result.processCheck!=Outcome::Passed || result.databaseCheck!=Outcome::Passed) return result;

    // First pass: one explicit operator GET. Recheck: the orchestrator supplies the
    // exact three typed entries. Never discard a conflicting sample to select a 200.
    if (later.size()!=1 && later.size()!=3) return result;
    bool seenProcess=false, seenDatabase=false;
    const Evidence* functional=nullptr;
    for (const auto& e:later) {
        if (e.id.empty() || e.observedAt>now_()) return result;
        if (const auto* live=std::get_if<ProcessObservation>(&e.observation)) {
            if (seenProcess || e.kind!=EvidenceKind::Process || e.id!=processKey ||
                e.observedAt!=live->observedAt || e.observedAt<=execution.finishedAt ||
                live->state!=ProcessState::Running || live->exitCode || live->controllerRequestedStop ||
                !same(live->identity,fresh)) return result;
            seenProcess=true;
        } else if (const auto* prior=std::get_if<DatabaseCheck>(&e.observation)) {
            if (seenDatabase || e.kind!=EvidenceKind::Database || e.id!=databaseKey ||
                e.observedAt!=prior->checkedAt || prior->checkedAt!=db.checkedAt ||
                !same(prior->checkedGeneration,old) || prior->configuredDatabaseKey!=db.configuredDatabaseKey ||
                !prior->writersConfirmedStopped || prior->integrity!=db.integrity ||
                prior->foreignKeys!=db.foreignKeys || prior->sanitizedDetail!=db.sanitizedDetail) return result;
            seenDatabase=true;
        } else {
            if (functional || e.kind!=EvidenceKind::Http || !std::holds_alternative<HttpObservation>(e.observation) ||
                e.id==processKey || e.id==databaseKey || e.id==plan.evidenceRefs[0] ||
                e.id==plan.evidenceRefs[1]) return result;
            functional=&e;
        }
    }
    if (!functional || seenDatabase!=seenProcess) return result;
    const auto& h=std::get<HttpObservation>(functional->observation);
    const auto matches=[&](const ConnectionSnapshot& s) {
        return s.attribution==Attribution::SnapshotCandidate && s.expectedTarget && same(*s.expectedTarget,fresh) &&
            s.flow.clientAddress==h.flow.clientAddress && s.flow.serverAddress==h.flow.serverAddress &&
            s.flow.clientPort==h.flow.clientPort && s.flow.serverPort==h.flow.serverPort &&
            s.queryStartedAt>execution.finishedAt && s.queryStartedAt<=s.queryFinishedAt &&
            s.queryFinishedAt<=now_();
    };
    if (h.observedAt!=functional->observedAt || h.observedAt<=execution.finishedAt ||
        h.method!=HttpMethod::Get || h.outcome!=HttpOutcome::Completed || h.captureUncertain ||
        !h.statusCode || !h.requestOrdinal || !h.observedInterval || h.observedInterval->count()<0 ||
        *h.observedInterval>std::chrono::seconds(2) || h.flow.serverAddress!="127.0.0.1" ||
        h.flow.clientAddress!="127.0.0.1" || !h.flow.clientPort || !h.flow.serverPort ||
        h.flow.serverPort!=configuration_.loopbackPort || !h.ownerSnapshot || !matches(*h.ownerSnapshot))
        return result;
    if (*h.statusCode!=200u) {
        result.functionalCheck=Outcome::Failed;
        result.evidence.push_back(*functional);
        return result;
    }
    // Corroborate current ownership without issuing any HTTP requests.
    if (expired()) return timeout;
    const auto proof=WindowsConnectionObserver{}.snapshot(h.flow,fresh);
    if (expired()) return timeout;
    const auto* snapshot=std::get_if<ConnectionSnapshot>(&proof);
    if (!snapshot || !matches(*snapshot)) return result;
    const auto finalObservation=target_.observe();
    const auto* last=std::get_if<ProcessObservation>(&finalObservation);
    if (expired()) return timeout;
    if (!last || !same(last->identity,fresh) || last->state!=ProcessState::Running ||
        last->controllerRequestedStop || last->exitCode || last->observedAt<snapshot->queryFinishedAt ||
        last->observedAt>now_()) {
        result.processCheck=Outcome::Inconclusive;
        return result;
    }
    result.functionalCheck=Outcome::Passed;
    result.evidence.push_back(*functional);
    return result;
}
} // namespace rivive::p3_draft
