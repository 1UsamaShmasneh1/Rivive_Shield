#include "p3_draft.hpp"

#include <future>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
using namespace rivive::p3_draft;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template<class T>
T value(Result<T> result) {
    if (const auto* failure = std::get_if<Error>(&result)) throw std::runtime_error(failure->sanitizedMessage);
    return std::get<T>(std::move(result));
}

template<class T>
void expectError(Result<T> result, ErrorCode expected) {
    const auto* failure = std::get_if<Error>(&result);
    require(failure && failure->code == expected, "Unexpected result or error code");
}

UtcTime at(int ms) { return UtcTime{std::chrono::milliseconds{ms}}; }

IncidentRecord pending(IncidentStatus status = IncidentStatus::Detected) {
    IncidentRecord record{};
    record.recordVersion = 11;
    record.incident.id = "incident-1";
    record.incident.revision = 3;
    record.incident.detectedAt = at(50);
    record.incident.status = status;
    record.incident.kind = IncidentKind::ResponseIncomplete;
    return record;
}

struct Repository final : IncidentRepository {
    std::vector<IncidentRecord> records{pending()};
    std::vector<IncidentRecord> historyWrites;
    std::optional<Error> readFailure;
    std::optional<Error> writeFailure;
    bool wrongReceipt = false;
    bool throwAwayClaim = false;
    bool failClaimRead = false;
    bool changeClaimVersion = false;
    bool failCompletion = false;
    bool failRetirement = false;
    bool wrongRetirementReceipt = false;
    bool missingRetirement = false;
    mutable int historyReads = 0;
    int retirements = 0;
    std::function<void()> afterSave;
    int saves = 0;
    int claims = 0;

    Result<std::vector<IncidentRecord>> loadPending() const override {
        if (readFailure) return *readFailure;
        return records;
    }
    Result<SaveReceipt> save(const IncidentRecord& next, Version expected) override {
        ++saves;
        if (failCompletion && !next.executions.empty())
            return Error{ErrorCode::Stale, "Concurrent write after claim"};
        if (writeFailure) return *writeFailure;
        if (records.size() != 1 || next.incident.id != records.front().incident.id ||
            records.front().recordVersion != expected || next.recordVersion != expected + 1)
            return Error{ErrorCode::Stale, "CAS rejected"};
        records.front() = next;
        historyWrites.push_back(next);
        if (afterSave) afterSave();
        return SaveReceipt{next.incident.id, wrongReceipt ? expected : next.recordVersion, at(400)};
    }
    Result<DispatchReceipt> claimDispatch(const IncidentId& id, const AttemptId& aid, Version version, UtcTime when) override {
        ++claims;
        auto& r = records.at(0);
        require(!historyWrites.empty() && historyWrites.back().recordVersion == version &&
            r.recordVersion == version && r.incident.id == id && r.attempts.back().id == aid &&
            r.attempts.back().status == AttemptStatus::Prepared && r.incident.status == IncidentStatus::AwaitingApproval,
            "Claim without matching durable preparation");
        r.incident.status = IncidentStatus::Executing;
        ++r.incident.revision;
        ++r.recordVersion;
        r.attempts.back().status = AttemptStatus::Dispatching;
        r.attempts.back().dispatchClaimedAt = when;
        historyWrites.push_back(r);
        if (throwAwayClaim) return Error{ErrorCode::OutcomeUncertain, "Lost claim receipt"};
        return DispatchReceipt{aid, id, r.recordVersion, when};
    }
    Result<IncidentRecord> load(const IncidentId& id) const override {
        auto r = records.at(0);
        require(id == r.incident.id, "Foreign incident load");
        if (failClaimRead && claims) return Error{ErrorCode::StorageUnavailable, "Post-claim reload failed"};
        if (changeClaimVersion && claims) ++r.recordVersion;
        if (missingRetirement) r.preparedTerminations.clear();
        return r;
    }
    Result<SaveReceipt> terminatePreparedAttempt(const IncidentId& id, const AttemptId& aid, Version version,
                                                UtcTime when, const std::string& reason) override {
        ++retirements;
        if (failRetirement) return Error{ErrorCode::OutcomeUncertain, "Termination failed"};
        auto& r = records.at(0);
        require(r.recordVersion == version && r.incident.id == id && r.attempts.back().id == aid &&
                r.attempts.back().status == AttemptStatus::Prepared, "Retired a claim or wrong attempt");
        r.preparedTerminations.push_back({aid,when,reason});
        ++r.recordVersion;
        return SaveReceipt{id, wrongRetirementReceipt ? version : r.recordVersion, when};
    }
    Result<std::vector<IncidentRecord>> history(std::size_t offset, std::size_t limit) const override {
        ++historyReads;
        require(offset == 3 && limit == 1, "History page changed");
        if (readFailure) return *readFailure;
        return records;
    }
};

struct Target final : OwnedDemoProcess {
    Result<ProcessIdentity> start(Deadline) override { throw std::logic_error("Unexpected start"); }
    Result<ProcessObservation> observe() override { throw std::logic_error("Unexpected process query"); }
    Status requestGracefulStop(const ProcessIdentity&, Deadline) override { throw std::logic_error("Unexpected stop"); }
    Status forceStop(const ProcessIdentity&, Deadline) override { throw std::logic_error("Unexpected force-stop"); }
};

struct Fixture {
    Repository store;
    Target target;
    Now now = [] { return at(400); };
    PlanPolicy policy{TargetConfiguration{}};
    DiagnosticAgent diagnosis{policy, now};
    RepairExecutor executor{target, store, policy, now};
    DatabaseVerifier db;
    RecoveryVerifier verifier{target, db, TargetConfiguration{}, now};
    IncidentStateMachine state;
    IncidentOrchestrator core{store, diagnosis, executor, verifier, state, now, 2};

    void open() { value(core.reconcileAfterRestart()); }
    Result<std::size_t> drain(std::size_t maximum = 2) {
        return core.processPending(maximum, std::chrono::steady_clock::now() + std::chrono::seconds{5});
    }
};

IncidentEvent processEvent() {
    const ProcessObservation observation{{"controller-a", 4, 7801, "creation-token-a"},
                                          ProcessState::Running, at(100), std::nullopt, false};
    return {"evt-process", "incident-1", 3, at(103),
            Evidence{"ev-process", at(100), EvidenceKind::Process, observation}};
}

IncidentEvent httpEvent() {
    const FlowKey flow{"127.0.0.1", 50100, "127.0.0.1", 8080};
    const HttpObservation observation{flow, 2, HttpMethod::Get, HttpOutcome::Completed, 503u,
                                      std::chrono::microseconds{350}, at(101), false, std::nullopt};
    return {"evt-http", "incident-1", 4, at(104),
            Evidence{"ev-http", at(101), EvidenceKind::Http, observation}};
}

void assertObservations(const IncidentRecord& record) {
    require(record.incident.id == "incident-1" && record.recordVersion == 13 &&
            record.incident.revision == 5, "Unexpected record identity or revisions");
    require(record.acceptedEventIds == std::vector<EventId>{"evt-process", "evt-http"}, "Lost event identity");
    const auto& evidence = record.incident.evidence;
    require(evidence.size() == 2, "Expected exactly two observations");
    const auto& first = std::get<ProcessObservation>(evidence[0].observation);
    require(evidence[0].id == "ev-process" && evidence[0].kind == EvidenceKind::Process &&
            evidence[0].observedAt == at(100) && first.observedAt == at(100) &&
            first.identity.controllerSessionId == "controller-a" && first.identity.generation == 4 &&
            first.identity.processId == 7801 && first.identity.creationToken == "creation-token-a",
            "Lost process provenance");
    const auto& second = std::get<HttpObservation>(evidence[1].observation);
    require(evidence[1].id == "ev-http" && evidence[1].kind == EvidenceKind::Http &&
            evidence[1].observedAt == at(101) && second.observedAt == at(101) &&
            second.flow.clientPort == 50100 && second.flow.serverPort == 8080 &&
            second.requestOrdinal == 2 && second.statusCode == 503u &&
            second.outcome == HttpOutcome::Completed && !second.ownerSnapshot, "Changed HTTP provenance");
}

void aggregate() {
    Fixture f;
    f.open();
    value(f.core.enqueue(processEvent()));
    value(f.core.enqueue(httpEvent()));
    require(value(f.drain(1)) == 1 && f.store.historyWrites.size() == 1, "Processing limit ignored");
    require(value(f.core.view()).recentActivity.empty(), "Queued HTTP observation leaked to the view");
    require(value(f.drain()) == 1 && f.store.records.size() == 1, "Expected one active incident");
    assertObservations(f.store.records.front());
    const auto visible = value(f.core.view());
    require(visible.durable && visible.current.has_value(), "No committed view");
    assertObservations(*visible.current);
    require(visible.recentActivity.size() == 1 && visible.recentActivity.front().statusCode == 503u &&
            !visible.recentActivity.front().ownerSnapshot, "Missing or misattributed committed HTTP observation");
    require(visible.current->incident.status == IncidentStatus::Detected &&
            f.store.historyWrites.front().incident.evidence.size() == 1 && f.store.claims == 0,
            "Append changed state, history or authority");
    for (Version revision : {5u, 6u}) {
        auto next = httpEvent();
        next.id += std::to_string(revision);
        next.expectedRevision = revision;
        auto& evidence = std::get<Evidence>(next.payload);
        evidence.id = next.id;
        std::get<HttpObservation>(evidence.observation).requestOrdinal = revision;
        value(f.core.enqueue(next));
        require(value(f.drain(1)) == 1, "Activity append failed");
    }
    f.open();
    const auto recent = value(f.core.view()).recentActivity;
    require(recent.size() == 2 && recent.front().requestOrdinal == 5 && recent.back().requestOrdinal == 6,
            "Reopened activity window lost its bound or order");
}

void outstanding(bool uncertain) {
    Fixture f;
    auto& record = f.store.records.front();
    record.incident.status = uncertain ? IncidentStatus::NeedsReview : IncidentStatus::Executing;
    record.attempts.push_back({"attempt-one", "incident-1", "plan-one", 1, "approval-one",
        uncertain ? AttemptStatus::Uncertain : AttemptStatus::Dispatching, at(70), at(80)});
    f.open();
    value(f.core.enqueue(processEvent()));
    value(f.core.enqueue(httpEvent()));
    require(value(f.drain()) == 2, "In-flight evidence was discarded");
    assertObservations(f.store.records.front());
    auto competing = processEvent();
    competing.id = "evt-second-approval";
    competing.expectedRevision = 5;
    competing.payload = Approval{"other-approval", "other-plan", 2, "incident-1", 5,
                                 ApprovalDecision::Approve, at(105), "synthetic operator"};
    auto second = competing;
    second.id = "evt-third-approval";
    std::get<Approval>(second.payload).id = "third-approval";
    std::promise<void> start;
    const auto ready = start.get_future().share();
    auto producer = [&](IncidentEvent request) {
        ready.wait();
        return f.core.enqueue(std::move(request));
    };
    auto firstRequest = std::async(std::launch::async, producer, competing);
    auto secondRequest = std::async(std::launch::async, producer, second);
    start.set_value();
    value(firstRequest.get());
    value(secondRequest.get());
    expectError(f.drain(), ErrorCode::Busy);
    expectError(f.drain(), ErrorCode::Busy);
    require(f.store.claims == 0 && f.store.saves == 2 &&
            record.attempts.size() == 1 && record.attempts.front().id == "attempt-one" &&
            record.incident.status == (uncertain ? IncidentStatus::NeedsReview : IncidentStatus::Executing),
            "Second attempt, claim, or implicit closure");
    require(!value(f.core.mayStartForSetup()), "Setup bypassed active recovery");
}

void contention() {
    Fixture f;
    f.open();
    auto foreign = processEvent();
    foreign.incidentId = "incident-2";
    value(f.core.enqueue(foreign));
    expectError(f.drain(), ErrorCode::Conflict);
    value(f.core.enqueue(processEvent()));
    auto stale = httpEvent();
    stale.expectedRevision = 3;
    value(f.core.enqueue(stale));
    expectError(f.core.enqueue(httpEvent()), ErrorCode::LimitExceeded);
    require(value(f.drain(1)) == 1, "First writer failed");
    expectError(f.drain(), ErrorCode::Stale);
    require(f.store.saves == 1 && f.store.records.size() == 1, "Stale/foreign event changed storage");
    auto conflicting = pending();
    conflicting.incident.id = "incident-2";
    f.store.records.push_back(conflicting);
    expectError(f.core.reconcileAfterRestart(), ErrorCode::Conflict);
    require(!value(f.core.view()).durable, "Conflicting pending records published as durable");
}

void storage() {
    for (const auto reason : {ErrorCode::Stale, ErrorCode::StorageUnavailable, ErrorCode::OutcomeUncertain}) {
        Fixture f;
        f.open();
        f.store.writeFailure = Error{reason, "injected save failure"};
        value(f.core.enqueue(processEvent()));
        expectError(f.drain(), reason);
        const auto view = value(f.core.view());
        require(!view.durable && view.repairsBlocked && view.current->incident.evidence.empty(), "Unsaved view published");
        expectError(f.drain(), reason);
        require(f.store.saves == 1 && f.store.claims == 0, "Failure retried an action");
    }
    Fixture f;
    f.open();
    f.store.wrongReceipt = true;
    value(f.core.enqueue(processEvent()));
    expectError(f.drain(), ErrorCode::OutcomeUncertain);
    require(value(f.core.view()).current->recordVersion == 11, "Unconfirmed record was published");
    f.open();
    require(value(f.core.view()).current->recordVersion == 12 && f.store.saves == 1 && f.store.claims == 0,
            "Reload should only observe the committed outcome");
}

void ownership() {
    Fixture f;
    f.open();
    auto producer = std::async(std::launch::async, [&] {
        value(f.core.enqueue(processEvent()));
        expectError(f.drain(), ErrorCode::NotOwner);
        expectError(f.core.reconcileAfterRestart(), ErrorCode::NotOwner);
        expectError(f.core.mayStartForSetup(), ErrorCode::NotOwner);
    });
    producer.get();
    value(f.core.enqueue(httpEvent()));
    require(value(f.drain()) == 2 && f.store.saves == 2, "Owner did not serialize both observations");
    assertObservations(f.store.records.front());
}

void duplicate() {
    Fixture f;
    f.open();
    value(f.core.enqueue(processEvent()));
    require(value(f.drain()) == 1, "First append missing");
    value(f.core.enqueue(processEvent()));
    expectError(f.drain(), ErrorCode::Unsupported);
    auto repeatedEvidence = processEvent();
    repeatedEvidence.id = "another-event";
    repeatedEvidence.expectedRevision = 4;
    value(f.core.enqueue(repeatedEvidence));
    expectError(f.drain(), ErrorCode::Conflict);
    auto malformed = httpEvent();
    std::get<Evidence>(malformed.payload).kind = EvidenceKind::Process;
    value(f.core.enqueue(malformed));
    expectError(f.drain(), ErrorCode::InvalidArgument);
    require(f.store.saves == 1 && f.store.claims == 0, "Invalid or duplicate evidence accepted");
}

void setup() {
    Fixture f;
    expectError(f.core.mayStartForSetup(), ErrorCode::Busy);
    f.store.records.clear();
    f.open();
    require(value(f.core.mayStartForSetup()), "Idle target rejected");
    f.store.records.push_back(pending());
    require(!value(f.core.mayStartForSetup()), "A newly persisted incident was bypassed");
    f.store.records.clear();
    value(f.core.enqueue(processEvent()));
    require(!value(f.core.mayStartForSetup()), "Queued work was bypassed");
    expectError(f.drain(), ErrorCode::NotFound);
    f.store.readFailure = Error{ErrorCode::StorageUnavailable, "injected load failure"};
    expectError(f.core.reconcileAfterRestart(), ErrorCode::StorageUnavailable);
    expectError(f.core.mayStartForSetup(), ErrorCode::StorageUnavailable);
    require(f.store.saves == 0 && f.store.claims == 0, "Unavailable target authorized an action");
}
IncidentEvent decision(Fixture& f) {
    auto& i = f.store.records.at(0).incident;
    i.status = IncidentStatus::AwaitingApproval;
    i.plans.push_back({"plan",i.id,1,ActionId::ForceStopOwnedTarget,{"demo",1,3,"owned"},
                       {"live"},at(100),at(500),"test"});
    return {"accept",i.id,i.revision,at(200),
            Approval{"yes","plan",1,i.id,i.revision,ApprovalDecision::Approve,at(200),"operator"}};
}

void policy() {
    Fixture f;
    const auto approval = decision(f);
    f.open();
    value(f.core.enqueue(approval));
    std::async(std::launch::async, [&] {
        expectError(f.drain(), ErrorCode::NotOwner);
        expectError(f.core.reconcileAfterRestart(), ErrorCode::NotOwner);
        expectError(f.core.enqueue({"forged", "incident-1", 3, at(201),
            ExecutionResult{"attempt-yes", ExecutionOutcome::Applied, {}, {}, at(201)}}), ErrorCode::NotOwner);
        auto newer = processEvent();
        newer.observedAt = at(205);
        auto& evidence = std::get<Evidence>(newer.payload);
        evidence.observedAt = std::get<ProcessObservation>(evidence.observation).observedAt = at(204);
        value(f.core.enqueue(std::move(newer)));
    }).get();
    expectError(f.drain(1), ErrorCode::Stale);
    require(!f.store.saves && !f.store.claims, "Stale approval reached storage");
    require(value(f.drain(1)) == 1, "Superseding evidence was lost");
    value(f.core.enqueue(approval));
    expectError(f.drain(1), ErrorCode::Stale);
    f.open();
    const auto snapshot = value(f.core.view());
    require(snapshot.durable && snapshot.current && snapshot.current->incident.revision == 4 &&
            snapshot.current->incident.evidence.size() == 1 && snapshot.current->attempts.empty() &&
            snapshot.current->incident.approvals.empty() && snapshot.current->executions.empty() &&
            f.store.saves == 1 && !f.store.claims, "A stale or forged result survived reconciliation");
}

void preparation() {
    for (int fault = 0; fault < 6; ++fault) {
        Fixture f;
        auto request = decision(f);
        f.open();
        if (fault == 0) f.store.wrongReceipt = true;
        if (fault == 1) f.store.writeFailure = Error{ErrorCode::Stale, "CAS lost"};
        if (fault == 2) f.store.writeFailure = Error{ErrorCode::OutcomeUncertain, "Commit uncertain"};
        if (fault == 3) {
            f.store.records.front().incident.plans.back().expiresAt = at(300);
            f.open();
        }
        if (fault == 5) f.store.afterSave = [&] {
            value(f.core.enqueue({"cancel","incident-1",3,at(201),
                ControlEvent{ControlEventKind::PlanInvalidated,{},"cancel"}}));
        };
        value(f.core.enqueue(request));
        if (fault == 4) value(f.core.enqueue({"invalidate","incident-1",3,at(201),
            ControlEvent{ControlEventKind::PlanInvalidated,{},"cancel"}}));
        require(std::holds_alternative<Error>(f.drain()) && !f.store.claims, "Unconfirmed approval dispatched");
        if (fault == 4) {
            require(value(f.drain()) == 1 && f.store.records.front().incident.status == IncidentStatus::Diagnosing,
                    "Queued invalidation ignored");
        }
        if (fault == 0 || fault == 5) {
            f.store.wrongReceipt = false;
            f.store.afterSave = {};
            require(value(f.core.view()).repairsBlocked && !f.store.retirements,
                    "A pending decision implicitly retired an attempt");
            f.open();
            require(!f.store.claims && f.store.retirements == 1 &&
                    f.store.records.front().incident.status == IncidentStatus::Diagnosing, "Uncertain prepare replayed");
        }
    }
}

void dispatch() {
    for (int fault = 0; fault < 5; ++fault) {
        Fixture f;
        const auto request = decision(f);
        f.open();
        f.store.throwAwayClaim = fault == 1;
        f.store.failClaimRead = fault == 2;
        f.store.changeClaimVersion = fault == 3;
        f.store.failCompletion = fault == 4;
        value(f.core.enqueue(request));
        const auto result = f.drain();
        const auto& r = f.store.records.front();
        require(f.store.claims == 1 && f.store.historyWrites.at(0).recordVersion == 12 &&
            f.store.historyWrites.at(1).recordVersion == 13, "Preparation and claim order");
        if (!fault) {
            require(value(result)==1 && r.recordVersion==14 && r.executions.size()==1 &&
                    r.attempts.back().status==AttemptStatus::Failed && r.incident.status==IncidentStatus::NeedsReview,
                    "Completion did not use the claim version");
            continue;
        }
        const auto view = value(f.core.view());
        require(std::holds_alternative<Error>(result) && !view.durable && view.repairsBlocked &&
                r.incident.status == IncidentStatus::Executing && r.executions.empty(), "Uncertain result published");
        require(std::holds_alternative<Error>(f.drain()) && f.store.claims == 1, "Claim retried");
        f.store.failCompletion = false;
        f.open();
        f.open();
        require(r.recordVersion == 14 && r.executions.size() == 1 && r.incident.status == IncidentStatus::NeedsReview &&
                r.attempts.back().status == AttemptStatus::Uncertain && f.store.claims == 1 &&
                value(f.core.view()).repairsBlocked, "Restart replayed or resolved an unknown effect");
        expectError(f.core.enqueue({"fake",r.incident.id,r.incident.revision,at(400),r.executions.back()}),
                    ErrorCode::NotOwner);
    }
}

void retirement() {
    for (int fault = 0; fault < 5; ++fault) {
        Fixture f;
        const auto request = decision(f);
        auto& r = f.store.records.front();
        r.incident.approvals.push_back(std::get<Approval>(request.payload));
        r.attempts.push_back({"attempt-yes", r.incident.id, "plan",1,"yes",AttemptStatus::Prepared,at(200),{}});
        f.store.failRetirement = fault == 0;
        f.store.wrongRetirementReceipt = fault == 1;
        f.store.missingRetirement = fault == 2;
        if (fault == 3) f.store.writeFailure = Error{ErrorCode::StorageUnavailable,"invalidation interrupted"};
        if (fault == 4) r.recordVersion = std::numeric_limits<Version>::max();
        require(std::holds_alternative<Error>(f.core.reconcileAfterRestart()) && !value(f.core.view()).durable &&
                r.incident.status == IncidentStatus::AwaitingApproval && f.store.claims == 0,
                "Retirement without full confirmation");
        if (fault == 4) {
            require(f.store.retirements == 0, "Wrapped restart version");
            continue;
        }
        f.store.failRetirement = f.store.wrongRetirementReceipt = f.store.missingRetirement = false;
        f.store.writeFailure.reset();
        f.open();
        f.open();
        require(r.incident.status == IncidentStatus::Diagnosing && r.preparedTerminations.size() == 1 &&
                r.recordVersion == 13 && f.store.claims == 0, "Restart did not finish invalidation exactly once");
    }
}

void history() {
    Fixture f;
    f.open();
    expectError(f.core.requestHistory(0, 101), ErrorCode::LimitExceeded);
    value(f.core.requestHistory(3, 1));
    expectError(f.core.requestHistory(3, 1), ErrorCode::Busy);
    require(value(f.core.view()).historyPending && !f.store.historyReads, "History loaded on producer");
    require(value(f.drain(1)) == 1 && value(f.core.view()).historyPage.size() == 1, "No history page");
    f.store.readFailure = Error{ErrorCode::StorageUnavailable, "No history"};
    value(f.core.requestHistory(3, 1));
    expectError(f.drain(), ErrorCode::StorageUnavailable);
    const auto view = value(f.core.view());
    require(view.historyError && !view.historyPending && view.historyOffset == 3 && view.historyPage.size()==1 &&
            f.store.historyReads == 2 && !f.store.saves, "Failed history read lost prior page");
}
#ifdef _WIN32
void runtime(std::string_view mode, const char* executable) {
    using namespace std::chrono_literals;
    namespace fs = std::filesystem;
    if (mode == "runtime_history_failure") {
        Fixture f;
        const auto approval = decision(f);
        f.open();
        f.store.readFailure = Error{ErrorCode::StorageUnavailable, "History unavailable"};
        value(f.core.requestHistory(3, 1));
        expectError(f.drain(), ErrorCode::StorageUnavailable);
        f.store.readFailure.reset();
        const auto view = value(f.core.view());
        const auto accepted = f.core.enqueue(approval);
        const auto work = f.drain();
        std::cout << "history failure: durable=" << view.durable << " blocked=" << view.repairsBlocked
                  << " writes=" << f.store.saves << " claims=" << f.store.claims << '\n';
        require(!view.durable && view.repairsBlocked && view.historyError && view.visibleError &&
                !f.store.saves && !f.store.claims, "History failure allowed dispatch");
        expectError(accepted, ErrorCode::Busy);
        expectError(work, ErrorCode::StorageUnavailable);
        expectError(f.core.mayStartForSetup(), ErrorCode::StorageUnavailable);
        f.open();
        require(value(f.drain()) == 0 && !f.store.claims, "Old approval survived reconciliation");
        return;
    }
    struct Capture final : PacketCapture {
        std::mutex mutex;
        std::condition_variable cv;
        int ticks = 0, permits = 0;
        bool opened = false, closed = false;
        std::thread::id owner;
        Status open(const CaptureConfiguration&) override {
            opened = true;
            owner = std::this_thread::get_id();
            return std::monostate{};
        }
        Result<std::size_t> readBatch(std::size_t, const PacketSink&, Deadline end) override {
            std::unique_lock<std::mutex> lock(mutex);
            ++ticks;
            cv.notify_all();
            if (!cv.wait_until(lock,end,[&]{return permits>0;})) return Error{ErrorCode::Expired,"tick expired"};
            --permits;
            return std::size_t{0};
        }
        Result<CaptureStatistics> statistics() const override { return CaptureStatistics{}; }
        void close() override { closed = true; }
        void waitTick(int n) {
            std::unique_lock<std::mutex> lock(mutex);
            require(cv.wait_for(lock,3s,[&]{return ticks>=n;}),"Missing worker tick");
        }
        void release() {
            std::lock_guard<std::mutex> lock(mutex);
            ++permits;
            cv.notify_all();
        }
    } capture;
    struct View final : DesktopView {
        std::mutex mutex;
        std::condition_variable cv;
        std::deque<std::function<void()>> queue;
        int renders = 0, errors = 0;
        bool blocked = false;
        void postToUi(std::function<void()> callback) override {
            std::lock_guard<std::mutex> lock(mutex);
            queue.push_back(std::move(callback));
            cv.notify_all();
        }
        void render(const OperatorView& view) override {
            ++renders;
            blocked = !view.durable && view.repairsBlocked && view.visibleError.has_value();
        }
        void showError(const Error&) override { ++errors; }
        void pump() {
            std::deque<std::function<void()>> ready;
            {
                std::unique_lock<std::mutex> lock(mutex);
                require(cv.wait_for(lock,3s,[&]{return !queue.empty();}),"No UI notification");
                ready.swap(queue);
            }
            for (const auto& callback : ready) callback();
        }
    } ui;
    struct Settings final : SettingsRepository {
        int writes = 0;
        bool fail = false;
        std::thread::id writer;
        Result<TargetConfiguration> load() const override { return TargetConfiguration{}; }
        Status save(const TargetConfiguration&) override {
            if (fail) return Error{ErrorCode::StorageUnavailable, "Settings write failed"};
            writer = std::this_thread::get_id();
            ++writes;
            return std::monostate{};
        }
    } settings;
    Fixture f;
    const bool active = mode=="runtime_blocked";
    const bool cancel = mode=="runtime_cancel";
    const bool saving = mode=="runtime_cancel_save";
    std::promise<void> writing, releaseWrite;
    const auto resume = releaseWrite.get_future().share();
    IncidentEvent request{};
    if (saving) {
        request = decision(f);
        f.store.afterSave = [&] {
            writing.set_value();
            (void)resume.wait_for(4s);
        };
    } else if (!active) f.store.records.clear();
    if (mode=="runtime_load_failure") f.store.readFailure=Error{ErrorCode::StorageUnavailable,"test"};
    const CaptureConfiguration cfg{"test",18001,128,512,1,1,1s,5s};
    const TargetConfiguration target{"fixture",fs::absolute(executable).u8string(),{"rs18_worker"},
                                     fs::temp_directory_path().u8string(),"test-db",18001};
    WindowsOwnedDemoProcess owned(target,"rs18-test");
    WindowsConnectionObserver connections;
    TcpStreamDecoder tcp(cfg,{});
    HttpSessionTracker http(cfg,{},f.now);
    Monitor monitor(capture,tcp,http,owned,connections,{},f.now);
    ControllerRuntime control(monitor,f.core,owned,ui,settings);
    value(control.startMonitoring(cfg));
    if (mode=="runtime_load_failure") {
        ui.pump();
        value(control.stopMonitoring(SteadyTime::clock::now()+2s));
        const auto v=value(f.core.view());
        require(!capture.opened && ui.errors==1 && !v.durable && v.repairsBlocked && !f.store.saves &&
                value(owned.observe()).state==ProcessState::NotStarted,"Startup failure did not block work");
        return;
    }
    capture.waitTick(1);
    if (mode == "runtime_setup_read" || mode == "runtime_settings_read" || mode == "runtime_settings_write") {
        ui.pump();
        settings.fail = mode == "runtime_settings_write";
        if (!settings.fail) f.store.readFailure = Error{ErrorCode::Busy, "Pending check unavailable"};
        if (mode == "runtime_setup_read") value(control.requestInitialStart());
        else value(control.requestSettingsSave(target));
        capture.release();
        ui.pump();
        (void)control.stopMonitoring(SteadyTime::clock::now());
        capture.release();
        value(control.stopMonitoring(SteadyTime::clock::now() + 2s));
        require(ui.errors == 1 && ui.blocked && capture.closed && capture.ticks == 1 &&
                !settings.writes && !f.store.saves && !f.store.claims &&
                value(owned.observe()).state == ProcessState::NotStarted, "Persistence fault left owner active");
        expectError(control.requestInitialStart(), ErrorCode::Busy);
        expectError(control.requestSettingsSave(target), ErrorCode::Busy);
        return;
    }
    if (saving) {
        value(f.core.enqueue(request));
        capture.release();
        require(writing.get_future().wait_for(2s)==std::future_status::ready,"Preparation did not reach storage");
        expectError(control.stopMonitoring(SteadyTime::clock::now()),ErrorCode::Expired);
        releaseWrite.set_value();
        value(control.stopMonitoring(SteadyTime::clock::now()+2s));
        require(f.store.saves==1 && !f.store.claims && !f.store.retirements &&
                f.store.records.front().attempts.back().status==AttemptStatus::Prepared &&
                value(f.core.view()).repairsBlocked,"Shutdown dispatched or retired an unconfirmed preparation");
        return;
    }
    expectError(control.startMonitoring(cfg),ErrorCode::Busy);
    value(control.requestSettingsSave(target));
    expectError(control.requestSettingsSave(target),ErrorCode::Busy);
    expectError(control.requestInitialStart(),ErrorCode::Busy);
    capture.release();
    capture.waitTick(2);
    require(value(f.core.view()).settingsSaved==!active && settings.writes==(active?0:1) &&
            (active || (settings.writer==capture.owner && settings.writer!=std::this_thread::get_id())),
            "Settings bypassed owner or active incident");
    value(control.requestInitialStart());
    expectError(control.requestInitialStart(),ErrorCode::Busy);
    if (!cancel) {
        capture.release();
        capture.waitTick(3);
    }
    // Stop while capture is blocked. A late tick must not execute setup.
    expectError(control.stopMonitoring(SteadyTime::clock::now()),ErrorCode::Expired);
    capture.release();
    value(control.stopMonitoring(SteadyTime::clock::now()+2s));
    value(control.stopMonitoring(SteadyTime::clock::now()+2s));
    ui.pump();
    require(capture.closed && !ui.renders && !ui.errors,"Callback touched the view after shutdown");
    const auto observed = value(owned.observe());
    if (active || cancel) require(observed.state==ProcessState::NotStarted,"Blocked or cancelled setup ran");
    else {
        require(observed.state==ProcessState::Running && observed.identity.generation==1,
                "Controller close stopped the owned worker or started it twice");
        value(owned.forceStop(observed.identity,SteadyTime::clock::now()+2s)); // Test teardown only.
    }
}
#endif
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view name{argv[1]};
    try {
        if (name == "aggregate") aggregate();
        else if (name == "in_flight") outstanding(false);
        else if (name == "uncertain") outstanding(true);
        else if (name == "contention") contention();
        else if (name == "storage") storage();
        else if (name == "ownership") ownership();
        else if (name == "duplicate") duplicate();
        else if (name == "setup") setup();
        else if (name == "policy") policy();
        else if (name == "preparation") preparation();
        else if (name == "dispatch") dispatch();
        else if (name == "retirement") retirement();
        else if (name == "history") history();
#ifdef _WIN32
        else if (name == "rs18_worker") std::this_thread::sleep_for(std::chrono::seconds{8});
        else if (name.substr(0,8) == "runtime_") runtime(name,argv[0]);
#endif
        else return 2;
        std::cout << "PASS " << name << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << name << ": " << error.what() << '\n';
        return 1;
    }
}
