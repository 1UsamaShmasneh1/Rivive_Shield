// Real RS-25 proposals, coordinator, state machine, SQLite store and recovery gates.
// Only native-refusal starts a bounded child of this test. No user booking data.
#include "DiagnosisProposal.h"
#include <sqlite3.h>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <string_view>

namespace {
using namespace rivive::p3_draft;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using S = IncidentStatus;
enum class Scenario { expiredEvidence, failedDatabase, success, stopAtLimit, stopLate, startAtLimit, startLate,
                      timeout, ambiguousStart, wrongIdentity, conflictingRefusal, unknownDatabase, conflictingLedger };

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
template<class T> T take(Result<T> result) {
    if (const auto* e = std::get_if<Error>(&result)) throw std::runtime_error(e->sanitizedMessage);
    return std::get<T>(std::move(result));
}
template<class T> bool denied(const Result<T>& result) { return std::holds_alternative<Error>(result); }
UtcTime utc() {
    return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
}
Deadline deadline() { return SteadyTime::clock::now() + 3s; }

// At every live read, inspect the durable decision from a separate connection.
// The first read must precede claim. A second read must see exactly one claim.
struct Target final : OwnedDemoProcess {
    SqliteConfiguration existing;
    ProcessObservation current;
    UtcTime clock{};
    unsigned stops = 0, starts = 0, reads = 0;
    Scenario scenario = Scenario::success;
    Target(SqliteConfiguration config, ProcessObservation initial)
        : existing(std::move(config)), current(std::move(initial)), clock(current.observedAt) {}
    IncidentRecord reopen() const {
        SqliteIncidentRepository reader(existing);
        return take(reader.load("incident"));
    }
    Result<ProcessObservation> observe() override {
        const auto r = reopen();
        const auto& i = r.incident;
        require(!r.attempts.empty() && !i.approvals.empty(), "Missing durable approval");
        const auto& attempt = r.attempts.back();
        const bool stopping = i.plans.back().action == ActionId::ForceStopOwnedTarget;
        const Version approved = stopping ? 5 : 10;
        const Version prepared = stopping ? 6 : 12;
        require(i.approvals.back().incidentRevision == approved, "Approval changed revision");
        if (i.status == S::AwaitingApproval) {
            require(reads == 0 && i.revision == approved && r.recordVersion == prepared &&
                    attempt.status == AttemptStatus::Prepared && !attempt.dispatchClaimedAt, "Bad preparation");
            // A stale writer must not claim this prepared action.
            SqliteIncidentRepository rival(existing);
            require(denied(rival.claimDispatch(i.id, attempt.id, prepared - 1, clock)), "Stale claim");
            require(reopen().recordVersion == prepared, "Failed claim changed record");
            ++reads;
        } else {
            require(i.status == S::Executing && i.revision == approved + 1 && r.recordVersion == prepared + 1 &&
                    attempt.status == AttemptStatus::Dispatching && attempt.dispatchClaimedAt == clock,
                    "Missing durable claim");
            if (reads == 1) {
                SqliteIncidentRepository rival(existing);
                require(denied(rival.claimDispatch(i.id, attempt.id, prepared, clock)) &&
                        denied(rival.claimDispatch(i.id, attempt.id, prepared + 1, clock)) &&
                        reopen().recordVersion == prepared + 1, "Duplicate claim");
            }
            ++reads;
        }
        current.observedAt = clock;
        return current;
    }
    Status forceStop(const ProcessIdentity& expected, Deadline) override {
        require(reads == 2 && !stops && !starts && expected.creationToken == current.identity.creationToken,
                "Stop before claim or repeated");
        ++stops;
        if (scenario == Scenario::timeout)
            return Error{ErrorCode::Expired, "Stop wait expired"};
        current = {current.identity, ProcessState::Exited, clock, 0u, true};
        return std::monostate{};
    }
    Result<ProcessIdentity> start(Deadline) override {
        require(reads == 2 && stops == 1 && !starts && current.controllerRequestedStop, "Unexpected start");
        ++starts;
        current = {{"session", 8, 3501, "new"}, ProcessState::Running, clock, {}, false};
        if (scenario == Scenario::ambiguousStart)
            return Error{ErrorCode::OutcomeUncertain, "Launch reply lost"};
        if (scenario == Scenario::conflictingRefusal)
            return Error{ErrorCode::NotFound, "Refusal contradicted by new generation"};
        if (scenario == Scenario::wrongIdentity)
            return ProcessIdentity{"session", 8, 3501, "other-creation"};
        return current.identity;
    }
    Status requestGracefulStop(const ProcessIdentity&, Deadline) override {
        throw std::logic_error("Unplanned action");
    }
};

// Close the sole fixture writer before presenting the parent/child database.
void createFixture(const fs::path& path, bool orphan) {
    sqlite3* raw = nullptr;
    const int rc = sqlite3_open_v2(path.u8string().c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    require(rc == SQLITE_OK && sqlite3_exec(raw,
        "PRAGMA foreign_keys=OFF; CREATE TABLE parent(id INTEGER PRIMARY KEY);"
        "CREATE TABLE child(p INTEGER REFERENCES parent(id));", nullptr, nullptr, nullptr) == SQLITE_OK,
        "Fixture initialization failed");
    if (orphan) require(sqlite3_exec(raw, "INSERT INTO child VALUES(7)", nullptr, nullptr, nullptr) == SQLITE_OK,
                        "Missing FK negative control");
}

void exercise(const fs::path& directory, Scenario scenario) {
    const bool orphan = scenario == Scenario::failedDatabase;
    const auto path = (directory / "incident.sqlite").u8string();
    const auto fixture = directory / "owned-bookings.sqlite";
    createFixture(fixture, orphan);
    const auto stamp = fs::last_write_time(fixture);
    const TargetConfiguration config{"demo", "fixture.exe", {}, ".", fixture.u8string(), 18090};
    const ProcessIdentity original{"session", 7, 3500, "old"};
    // SQLite validates completions against wall time. Keep the entire simulated
    // interval in the past, including both sides of the five-second boundary.
    const bool delayedStart = scenario == Scenario::startAtLimit || scenario == Scenario::startLate;
    const bool preClaim = scenario == Scenario::expiredEvidence || scenario == Scenario::conflictingLedger;
    const auto epoch = utc() - (delayedStart || preClaim ||
                               scenario == Scenario::stopLate || scenario == Scenario::stopAtLimit ? 6s : 250ms);
    Target target({path, 1s, SqliteOpenMode::OpenExisting},
                  {original, ProcessState::Running, epoch, {}, false});
    target.scenario = scenario;
    // Move only the injected clock, after the second read has seen a committed
    // claim. The oldest current proof is the original response for stop and
    // the stop confirmation for restart, both timestamped at epoch.
    auto dispatchAge = 0ms;
    const Now now = [&] {
        return dispatchAge != 0ms && target.reads >= 2 ? epoch + dispatchAge : target.clock;
    };
    const PlanPolicy policy(config);
    const DatabaseVerifier db;
    require(denied(db.check(config.bookingDatabasePath, target.current, deadline())), "Check before stop");
    SqliteIncidentRepository store({path, 1s, SqliteOpenMode::InitializeNew});
    DiagnosticAgent agent(policy, now);
    RepairExecutor executor(target, store, policy, now);
    RecoveryVerifier verifier(target, db, config, now);
    const IncidentStateMachine machine;
    IncidentOrchestrator core(store, agent, executor, verifier, machine, now, 8);
    take(core.reconcileAfterRestart());
    const auto send = [&](const char* key, Version revision, auto payload) {
        try {
            take(core.enqueue({key, "incident", revision, now(), payload}));
            const auto result = core.processPending(1, deadline());
            if (dispatchAge == 5001ms) {
                const auto* error = std::get_if<Error>(&result);
                const auto claimed = target.reopen();
                const bool stopping = scenario == Scenario::stopLate;
                std::cout << key << " at 5001ms: stops=" << target.stops << " starts=" << target.starts << '\n';
                require(error && error->code == ErrorCode::OutcomeUncertain && target.reads == 2 &&
                        target.stops == (stopping ? 0u : 1u) && !target.starts &&
                        claimed.incident.status == S::Executing && claimed.recordVersion == (stopping ? 7u : 13u) &&
                        claimed.attempts.size() == (stopping ? 1u : 2u) &&
                        claimed.attempts.back().status == AttemptStatus::Dispatching &&
                        claimed.attempts.back().dispatchClaimedAt && claimed.executions.size() + 1 == claimed.attempts.size() &&
                        take(core.view()).repairsBlocked, "Stale proof reached a process call after claim");
                take(core.reconcileAfterRestart());
                const auto reconciled = target.reopen();
                require(reconciled.incident.status == S::NeedsReview &&
                        reconciled.recordVersion == claimed.recordVersion + 1 &&
                        reconciled.attempts.back().status == AttemptStatus::Uncertain &&
                        reconciled.attempts.back().dispatchClaimedAt == claimed.attempts.back().dispatchClaimedAt &&
                        reconciled.executions.size() == claimed.attempts.size() &&
                        reconciled.executions.back().outcome == ExecutionOutcome::Uncertain &&
                        take(core.view()).repairsBlocked, "Lost claim or unsafe restart");
                take(core.reconcileAfterRestart());
                require(target.reopen().recordVersion == reconciled.recordVersion && target.reads == 2 &&
                        target.stops == (stopping ? 0u : 1u) && !target.starts, "Dispatch replayed");
                std::cout << "PASS post-claim refusal, NeedsReview, no replay\n";
                return;
            }
            require(take(result) == 1, "Unprocessed event");
        } catch (const std::exception& e) {
            throw std::runtime_error(std::string(key) + " - " + e.what());
        }
    };
    const FlowKey flow{"127.0.0.1", 54000, "127.0.0.1", config.loopbackPort};
    const auto response = [&](const char* key, std::uint64_t ordinal) {
        return Evidence{key, epoch, EvidenceKind::Http, HttpObservation{
            flow, ordinal, HttpMethod::Get, HttpOutcome::Completed, 503u, 25ms, epoch, false,
            ConnectionSnapshot{flow, epoch, epoch, original, Attribution::SnapshotCandidate}}};
    };
    send("one", 0, response("a", 1));
    send("two", 1, Evidence{"running", epoch, EvidenceKind::Process, target.current});
    send("three", 2, response("b", 2));
    send("diagnose", 3, ControlEvent{ControlEventKind::BeginDiagnosis, {}, "review"});
    const auto diagnosing = target.reopen().incident;
    const std::vector<EvidenceId> attributed{"a", "b"};
    const auto diagnosis = take(rivive::rs25::buildProposal(
        {diagnosing, original, config.loopbackPort, config.bookingDatabasePath, epoch - 5s,
         epoch, attributed, false, 2}, "stop", 1, epoch + 1min,
        [&](const auto& p, const auto& i, auto t) { return policy.validate(p, i, t); }));
    require(diagnosis.proposedPlan.has_value(), "Missing RS25-R2 plan");
    send("plan-stop", 4, diagnosis);
    const auto stop = *diagnosis.proposedPlan;
    const Approval stopYes{"stop-yes", stop.id, 1, "incident", 5, ApprovalDecision::Approve, epoch, "operator"};
    const auto waiting = target.reopen();
    require(waiting.incident.revision == 5 && waiting.incident.status == S::AwaitingApproval &&
            waiting.attempts.empty() && waiting.incident.approvals.empty(), "Automatic stop");
    auto changed = stop;
    ++changed.expectedProcess.generation;
    require(denied(policy.revalidate(changed, stopYes, waiting.incident, target.current, epoch)), "Changed target");
    changed = stop;
    ++changed.revision;
    require(denied(policy.revalidate(changed, stopYes, waiting.incident, target.current, epoch)), "Changed revision");
    require(denied(policy.revalidate(stop, stopYes, waiting.incident, target.current, stop.expiresAt)), "Expiration");
    auto fresh = target.current;
    fresh.observedAt = epoch + 5001ms;
    require(denied(policy.revalidate(stop, stopYes, waiting.incident, fresh, fresh.observedAt)), "Aged before claim");
    require(denied(store.claimDispatch("incident", "attempt-stop-yes", waiting.recordVersion, now())),
            "Claim without approval");
    require(target.reopen().recordVersion == 5 && !target.stops && !target.starts, "Rejection wrote state");
    take(policy.revalidate(stop, stopYes, waiting.incident, target.current, epoch));
    if (preClaim) {
        // The operator decided while evidence was fresh. Delay delivery until
        // the real executor must refuse the already persisted preparation.
        target.clock = epoch + 5001ms;
        take(core.enqueue({"approve-stop", "incident", 5, now(), stopYes}));
        const auto result = core.processPending(1, deadline());
        const auto* error = std::get_if<Error>(&result);
        const auto after = target.reopen();
        require(error && error->code == ErrorCode::Stale && target.reads == 1 &&
                !target.stops && !target.starts && after.recordVersion == 6 &&
                after.incident.status == S::AwaitingApproval && after.incident.revision == 5 &&
                after.attempts.size() == 1 && after.attempts.back().status == AttemptStatus::Prepared &&
                !after.attempts.back().dispatchClaimedAt && after.executions.empty() &&
                take(core.view()).repairsBlocked, "Late evidence reached dispatch");
        if (scenario == Scenario::conflictingLedger) {
            // Simulate inconsistent persistence on the disposable file. Leave all triggers enabled.
            sqlite3* raw = nullptr;
            const int opened = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
            const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(raw, sqlite3_close);
            require(opened == SQLITE_OK && sqlite3_exec(raw,
                "PRAGMA foreign_keys=ON; INSERT INTO execution_observations "
                "SELECT attempt_id,'Uncertain',NULL,NULL,prepared_at_ms FROM attempts WHERE status='Prepared'",
                nullptr, nullptr, nullptr) == SQLITE_OK && sqlite3_changes(raw) == 1, "Missing conflict fixture");
            const auto reload = core.reconcileAfterRestart();
            const auto view = take(core.view());
            require(denied(reload) && !view.durable && view.repairsBlocked && view.visibleError &&
                    denied(store.load("incident")) && denied(core.mayStartForSetup()) &&
                    take(store.history(0, 10)).size() == 6 && !target.stops && !target.starts,
                    "Unexpected execution record silently retired as unclaimed");
            std::cout << "PASS conflicting execution blocks reconciliation, zero claims or retirement\n";
            return;
        }
        take(core.reconcileAfterRestart());
        take(core.reconcileAfterRestart());
        const auto retired = target.reopen();
        require(retired.preparedTerminations.size() == 1 &&
                retired.preparedTerminations.front().attemptId == after.attempts.back().id &&
                retired.preparedTerminations.front().reasonCode == "ControllerRestart" &&
                retired.incident.status == S::Diagnosing && !retired.attempts.back().dispatchClaimedAt &&
                retired.executions.empty() && !target.stops && !target.starts, "Unclaimed preparation replayed");
        std::cout << "PASS RS13 stale at 5001ms, Prepared retired once, no claim or execution\n";
        return;
    }
    const auto verifyUncertain = [&](bool stopFault) {
        take(core.reconcileAfterRestart());
        const auto r = target.reopen();
        const auto n = stopFault ? 1u : 2u;
        require(r.incident.status == S::NeedsReview && r.attempts.size() == n && r.executions.size() == n &&
                r.attempts.back().status == AttemptStatus::Uncertain && r.attempts.back().dispatchClaimedAt &&
                r.executions.back().outcome == ExecutionOutcome::Uncertain && r.executions.back().failure &&
                !r.executions.back().resultingProcess && take(core.view()).repairsBlocked, "Ambiguous action credited");
        const auto& attempt = r.attempts.back();
        const auto& approval = r.incident.approvals.back();
        const auto& plan = r.incident.plans.back();
        target.clock += 1ms;
        auto live = target.current;
        live.observedAt = now();
        const HttpObservation ok{flow, 3, HttpMethod::Get, HttpOutcome::Completed, 200u, 1ms, now(), false,
                                 ConnectionSnapshot{flow, now(), now(), live.identity, Attribution::SnapshotCandidate}};
        const Evidence process{"healthy-process", now(), EvidenceKind::Process, live};
        const Evidence http{"healthy-http", now(), EvidenceKind::Http, ok};
        send("healthy-1", r.incident.revision, process);
        send("healthy-2", r.incident.revision + 1, http);
        auto proof = std::vector<Evidence>{process, http};
        if (!stopFault) proof.push_back(r.incident.evidence.back());
        const VerificationBatch pass{attempt.id, CheckOutcome::Passed, CheckOutcome::Passed, CheckOutcome::Passed, proof};
        const auto rev = r.incident.revision + 2;
        take(core.enqueue({"would-close", "incident", rev, now(), pass}));
        require(denied(core.processPending(1, deadline())), "Healthy reads closed uncertainty");
        take(core.enqueue({"repeat", "incident", rev, now(), approval}));
        require(denied(core.processPending(1, deadline())) &&
                denied(core.proposeManualStop("incident", live.identity, "new-stop", now() + 1s)) &&
                denied(executor.executeOnce(plan.id, approval.id, attempt.id, "incident", deadline())) &&
                !take(core.mayStartForSetup()), "Uncertain action bypassed");
        take(core.reconcileAfterRestart());
        const auto finalRecord = target.reopen();
        require(finalRecord.incident.status == S::NeedsReview && finalRecord.recordVersion == r.recordVersion + 2 &&
                finalRecord.executions.size() == n && finalRecord.verifications.empty() &&
                finalRecord.attempts.back().status == AttemptStatus::Uncertain &&
                finalRecord.incident.evidence.size() == r.incident.evidence.size() + 2 &&
                finalRecord.incident.evidence.back().id == http.id && take(store.loadPending()).size() == 1 &&
                take(core.view()).repairsBlocked && target.stops == 1 && target.starts == n - 1,
                "Unknown outcome changed or replayed");
        std::cout << "PASS Uncertain, NeedsReview after HTTP 200, stops=" << target.stops
                  << " starts=" << target.starts << " no replay\n";
    };
    if (scenario == Scenario::stopAtLimit) dispatchAge = 5000ms;
    if (scenario == Scenario::stopLate) dispatchAge = 5001ms;
    send("approve-stop", 5, stopYes);
    if (scenario == Scenario::stopLate) return;
    if (scenario == Scenario::timeout) return verifyUncertain(true);
    const auto stopped = target.reopen();
    require(stopped.incident.status == S::NeedsReview && stopped.incident.revision == 7 &&
            stopped.recordVersion == 8 && stopped.executions.size() == 1 &&
            stopped.attempts.back().status == AttemptStatus::Succeeded && target.stops == 1 && !target.starts,
            "Unconfirmed stop or automatic restart");
    if (scenario == Scenario::stopAtLimit) {
        std::cout << "PASS stop at 5000ms after claim validation\n";
        return;
    }
    send("stopped", 7, Evidence{"stopped", epoch, EvidenceKind::Process, target.current});
    auto audit = take(db.check(config.bookingDatabasePath, target.current, deadline()));
    require(fs::last_write_time(fixture) == stamp && audit.integrity == CheckOutcome::Passed &&
            audit.foreignKeys == (orphan ? CheckOutcome::Failed : CheckOutcome::Passed), "SQLite check result");
    // In delayed-start cases only, replay the verified fixture result on the
    // simulated timeline, one millisecond after stop. The audit itself is
    // still fresh at 5001 ms, isolating the age of the stop confirmation.
    if (delayedStart) audit.checkedAt = epoch + 1ms;
    if (scenario == Scenario::unknownDatabase) audit.integrity = CheckOutcome::Inconclusive;
    target.clock = audit.checkedAt;
    send("audit", 8, Evidence{"audit", now(), EvidenceKind::Database, audit});
    const auto review = target.reopen();
    require(review.incident.status == S::NeedsReview && review.incident.revision == 9 &&
            review.recordVersion == 10 && !target.starts, "Database result authorized start");
    const RepairPlan start{"start", "incident", 2, ActionId::StartStoppedOwnedTarget, original,
                           {"stopped", "audit"}, now(), now() + 1min, "Separate start"};
    const DiagnosisResult next{review.incident.kind, start, {"RS25-P3-R2-v1", {}, start.evidenceRefs, now()},
                               "Post-stop review"};
    const IncidentEvent ready{"plan-start", "incident", 9, now(), next};
    if (orphan || scenario == Scenario::unknownDatabase) {
        require(denied(policy.validate(start, review.incident, now())) && denied(machine.apply(review, ready)) &&
                !target.starts && target.reopen().recordVersion == 10, "Failed FK check allowed start");
        std::cout << "PASS failed or inconclusive database check remains stopped in NeedsReview\n";
        return;
    }
    take(policy.validate(start, review.incident, now()));
    // Corrupt the old proof in otherwise valid append operations. The real
    // store must refuse both, even if a revision still fits a plausible range.
    for (bool revision : {true, false}) {
        auto altered = review;
        if (revision) --altered.incident.approvals.front().incidentRevision;
        else altered.incident.ruleAudits.front().evidenceRefs.back() = "missing";
        altered.incident.plans.push_back(start);
        altered.incident.ruleAudits.push_back(next.audit);
        altered.incident.status = S::AwaitingApproval;
        ++altered.incident.revision;
        ++altered.recordVersion;
        altered.acceptedEventIds.push_back(ready.id);
        require(denied(store.save(altered, review.recordVersion)) && target.reopen().recordVersion == 10,
                "Rewritten approval or audit persisted");
    }
    send("plan-start", 9, next);
    const auto pending = target.reopen();
    require(pending.incident.status == S::AwaitingApproval && pending.incident.revision == 10 &&
            pending.incident.approvals.size() == 1 && !target.starts, "Missing separate decision");
    target.current.observedAt = now();
    const Approval startYes{"start-yes", start.id, 2, "incident", 10, ApprovalDecision::Approve, now(), "operator"};
    auto mixed = pending.incident;
    ++std::get<ProcessObservation>(mixed.evidence[1].observation).identity.generation;
    require(denied(policy.revalidate(start, startYes, mixed, target.current, now())), "B1");
    require(denied(policy.revalidate(start, stopYes, pending.incident, target.current, now())) &&
            denied(machine.apply(pending, {"reuse", "incident", 10, now(), stopYes})) &&
            !target.starts && target.reopen().recordVersion == 11, "Reused stop approval");
    take(policy.revalidate(start, startYes, pending.incident, target.current, now()));
    target.reads = 0;
    if (scenario == Scenario::startAtLimit) dispatchAge = 5000ms;
    if (scenario == Scenario::startLate) dispatchAge = 5001ms;
    send("approve-start", 10, startYes);
    if (scenario == Scenario::startLate) return;
    if (scenario == Scenario::ambiguousStart || scenario == Scenario::wrongIdentity ||
        scenario == Scenario::conflictingRefusal) return verifyUncertain(false);
    const auto done = target.reopen();
    require(done.incident.status == S::Verifying && done.incident.revision == 12 && done.recordVersion == 14 &&
            done.executions.size() == 2 && done.attempts.size() == 2 && done.incident.approvals.size() == 2 &&
            target.stops == 1 && target.starts == 1 && target.current.identity.generation > original.generation &&
            take(store.loadPending()).size() == 1 && take(store.history(0, 20)).size() == 14,
            "Missing new lifetime or premature closure");
    std::cout << "PASS RS13 two decisions, two durable claims, revision 12 / version 14, Verifying\n";
    if (scenario == Scenario::startAtLimit) std::cout << "PASS start at 5000ms after claim validation\n";
}
} // namespace

int main(int argc, char** argv) {
    const std::string_view mode = argc == 2 ? argv[1] : "";
    if (mode == "child") return 0;
    if (mode == "native-refusal") {
        try {
            const auto dir = fs::temp_directory_path() / ("rs19-native-" +
                std::to_string(SteadyTime::clock::now().time_since_epoch().count()));
            require(fs::create_directory(dir) && fs::create_directory(dir / "work"), "Fresh directory");
            const auto path = (dir / "incident.sqlite").u8string();
            const TargetConfiguration config{"demo", fs::absolute(argv[0]).u8string(), {"child"},
                (dir / "work").u8string(), (dir / "unused.sqlite").u8string(), 18090};
            {
                WindowsOwnedDemoProcess target(config, "native");
                const auto original = take(target.start(deadline()));
                auto exited = take(target.observe());
                const auto end = deadline();
                while (exited.state == ProcessState::Running && SteadyTime::clock::now() < end) {
                    std::this_thread::sleep_for(5ms);
                    exited = take(target.observe());
                }
                require(exited.state == ProcessState::Exited && exited.exitCode == 0 && !exited.controllerRequestedStop,
                        "Test child did not exit normally");
                const PlanPolicy policy(config);
                const DatabaseVerifier db;
                SqliteIncidentRepository store({path, 1s, SqliteOpenMode::InitializeNew});
                DiagnosticAgent agent(policy, utc);
                RepairExecutor executor(target, store, policy, utc);
                RecoveryVerifier verifier(target, db, config, utc);
                const IncidentStateMachine machine;
                IncidentOrchestrator core(store, agent, executor, verifier, machine, utc, 8);
                take(core.reconcileAfterRestart());
                const auto submit = [&](const char* key, Version rev, auto payload) {
                    take(core.enqueue({key, "native", rev, utc(), payload}));
                    require(take(core.processPending(1, deadline())) == 1, "Missing native event");
                };
                submit("exit", 0, Evidence{"exited", exited.observedAt, EvidenceKind::Process, exited});
                submit("diagnose", 1, ControlEvent{ControlEventKind::BeginDiagnosis, {}, "test child exit"});
                const RepairPlan plan{"start", "native", 1, ActionId::StartStoppedOwnedTarget, original,
                                      {"exited"}, utc(), utc() + 5s, "Restart the test child"};
                submit("plan", 2, DiagnosisResult{IncidentKind::ProcessExited, plan,
                    {"RS25-P3-R2-v1", "RS25-R1", plan.evidenceRefs, utc()}, "Child exited"});
                require(fs::remove(dir / "work"), "Could not remove the empty fixture directory");
                submit("approve", 3, Approval{"yes", "start", 1, "native", 3, ApprovalDecision::Approve, utc(), "test"});
                take(core.reconcileAfterRestart());
                require(denied(executor.executeOnce("start", "yes", "attempt-yes", "native", deadline())) &&
                        !take(core.mayStartForSetup()), "Failed attempt replayable");
            }
            {
                SqliteIncidentRepository reopened({path, 1s, SqliteOpenMode::OpenExisting});
                const auto r = take(reopened.load("native"));
                require(r.recordVersion == 6 && r.incident.status == S::NeedsReview && r.attempts.size() == 1 &&
                        r.executions.size() == 1 && r.attempts.front().dispatchClaimedAt &&
                        r.executions.front().failure && r.executions.front().failure->code == ErrorCode::NotFound &&
                        !r.executions.front().resultingProcess && take(reopened.loadPending()).size() == 1,
                        "Missing Windows refusal evidence");
                require(r.attempts.front().status == AttemptStatus::Failed &&
                        r.executions.front().outcome == ExecutionOutcome::KnownFailure,
                        "Confirmed pre-launch refusal stored as uncertain");
            }
            require(fs::remove(dir / "incident.sqlite") && fs::remove(dir), "Unexpected fixture output");
            std::cout << "PASS Windows missing directory, one claim, KnownFailure, Failed, NeedsReview after reopen\n";
            return 0;
        } catch (const std::exception& e) {
            std::cerr << "FAIL native-refusal " << e.what() << '\n';
            return 1;
        }
    }
    unsigned failures = 0;
    std::vector<Scenario> scenarios;
    if (argc == 1) scenarios = {Scenario::expiredEvidence, Scenario::failedDatabase, Scenario::success,
                                Scenario::stopAtLimit, Scenario::stopLate, Scenario::startAtLimit, Scenario::startLate};
    else if (mode == "unclaimed") scenarios = {Scenario::expiredEvidence};
    else if (mode == "conflicting-ledger") scenarios = {Scenario::conflictingLedger};
    else if (mode == "timeout") scenarios = {Scenario::timeout};
    else if (mode == "ambiguous-start") scenarios = {Scenario::ambiguousStart};
    else if (mode == "wrong-identity") scenarios = {Scenario::wrongIdentity};
    else if (mode == "conflicting-refusal") scenarios = {Scenario::conflictingRefusal};
    else if (mode == "unknown-database") scenarios = {Scenario::unknownDatabase};
    else return 2;
    for (auto scenario : scenarios) {
        try {
            const auto dir = fs::temp_directory_path() / ("rs13-" + std::to_string(static_cast<int>(scenario)) + "-" +
                std::to_string(SteadyTime::clock::now().time_since_epoch().count()));
            require(fs::create_directory(dir), "Fresh test directory unavailable");
            exercise(dir, scenario);
            fs::remove(dir / "incident.sqlite");
            fs::remove(dir / "owned-bookings.sqlite");
            require(fs::remove(dir), "Unexpected fixture output");
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << (mode.empty() ? "RS13" : mode) << " " << error.what() << '\n';
            ++failures;
        }
    }
    return failures ? 1 : 0;
}
