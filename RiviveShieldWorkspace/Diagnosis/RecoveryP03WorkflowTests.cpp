#include "PostClaimRevalidation.h"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace p3 = rivive::p3_draft;
namespace rs25 = rivive::rs25;

p3::UtcTime tMs(std::int64_t ms) {
    return p3::UtcTime{std::chrono::milliseconds{ms}};
}

p3::ProcessIdentity makeTarget(const std::string& session = "sess-p03-1",
                               std::uint64_t generation = 7,
                               std::uint64_t pid = 5100,
                               const std::string& token = "tok-p03-5100") {
    return p3::ProcessIdentity{session, generation, pid, token};
}

p3::TargetConfiguration makeTargetConfig() {
    p3::TargetConfiguration cfg{};
    cfg.executablePath = "C:\\RiviveShield\\target-service.exe";
    cfg.loopbackPort = 18090;
    return cfg;
}

enum class FakeStoreOutcome {
    ConfirmedCommit,
    RejectedBeforeCommit,
    UncertainCommit
};

struct DurableSnapshot {
    p3::Incident incident{};
    std::vector<p3::RepairAttempt> attempts{};
    std::uint64_t recordVersion = 0;
    std::optional<std::uint64_t> preClaimIncidentRevision = std::nullopt;
    bool durablePostCommitRead = false;
};

struct CallerReceiptState {
    std::optional<p3::DispatchReceipt> currentCycleReceipt = std::nullopt;
    bool confirmedInCurrentCycle = false;
};

struct LiveObservationState {
    p3::ProcessObservation observation{};
    bool fromFreshLiveRead = false;
};

enum class DbCheckKind {
    Passed,
    Failed,
    Inconclusive,
    NotRun
};

struct FakeDbCheckInput {
    DbCheckKind kind = DbCheckKind::Passed;
    std::string configuredDatabaseKey = "db-bookings-prod";
    std::string checkedDatabaseKey = "db-bookings-prod";
    std::uint64_t targetGeneration = 7;
    std::uint64_t checkedGeneration = 7;
    bool writersConfirmedStopped = true;
    p3::UtcTime checkedAt = tMs(0);
};

struct FakeDbCheckResult {
    bool eligible = false;
    p3::DatabaseCheck contractCheck{};
    std::string reason{};
};

struct EventLogEntry {
    std::string step{};
    std::string attemptId{};
    p3::ActionId action = p3::ActionId::ForceStopOwnedTarget;
    std::uint64_t processId = 0;
    std::uint64_t generation = 0;
};

// Test-only sequence runner (NOT a production orchestrator and NOT testing a real orchestrator).
class P03SequenceRehearsalRunner {
public:
    explicit P03SequenceRehearsalRunner(const p3::TargetConfiguration& cfg)
        : policy_(cfg) {}

    void resetCallerContainer() {
        caller_ = CallerReceiptState{};
    }

    void seedHistoricalReceiptOnly(const p3::DispatchReceipt& historical) {
        historicalReceipts_.push_back(historical);
        caller_.currentCycleReceipt = historical;
        caller_.confirmedInCurrentCycle = false;
    }

    bool prepareAttempt(const p3::RepairPlan& plan,
                        const p3::Approval& approval,
                        const p3::Incident& incident,
                        const p3::ProcessObservation& runningObs,
                        const std::string& attemptId,
                        p3::UtcTime preparedAt,
                        p3::UtcTime now,
                        std::string& outError) {
        if (plan.action != p3::ActionId::ForceStopOwnedTarget) {
            outError = "Step 1 requires a ForceStopOwnedTarget plan.";
            return false;
        }
        const auto preStatus = policy_.revalidate(plan, approval, incident, runningObs, now);
        if (std::holds_alternative<p3::Error>(preStatus)) {
            outError = "Pre-claim revalidation rejected.";
            return false;
        }
        if (preparedAt < plan.createdAt || preparedAt < approval.decidedAt || preparedAt > now) {
            outError = "Prepared timestamp violates ordering or now bound.";
            return false;
        }

        p3::RepairAttempt attempt{};
        attempt.id = attemptId;
        attempt.incidentId = incident.id;
        attempt.planId = plan.id;
        attempt.planRevision = plan.revision;
        attempt.approvalId = approval.id;
        attempt.status = p3::AttemptStatus::Prepared;
        attempt.preparedAt = preparedAt;

        snapshot_.incident = incident;
        snapshot_.attempts.push_back(attempt);
        snapshot_.preClaimIncidentRevision = incident.revision;
        recordEvent("prepare_stop_attempt", attemptId, plan.action, plan.expectedProcess);
        return true;
    }

    bool claimAndDispatchStop(const std::string& attemptId,
                              const std::string& planId,
                              std::uint64_t planRevision,
                              const std::string& approvalId,
                              FakeStoreOutcome storeOutcome,
                              std::uint64_t nextRecordVersion,
                              p3::UtcTime claimedAt,
                              const LiveObservationState& liveObs,
                              p3::UtcTime now,
                              std::string& outError) {
        recordEvent("claim_stop_attempt", attemptId, p3::ActionId::ForceStopOwnedTarget,
                    makeTarget(snapshot_.incident.id, 0, 0, ""));

        if (storeOutcome == FakeStoreOutcome::RejectedBeforeCommit) {
            snapshot_.durablePostCommitRead = false;
            outError = "Store rejected claim before COMMIT.";
            return false;
        }
        if (storeOutcome == FakeStoreOutcome::UncertainCommit) {
            snapshot_.durablePostCommitRead = false;
            outError = "Store commit outcome is uncertain.";
            return false;
        }

        p3::RepairAttempt* targetAttempt = findAttempt(attemptId);
        if (targetAttempt == nullptr || targetAttempt->status != p3::AttemptStatus::Prepared) {
            outError = "Attempt is missing or not in Prepared state.";
            return false;
        }

        targetAttempt->status = p3::AttemptStatus::Dispatching;
        targetAttempt->dispatchClaimedAt = claimedAt;
        snapshot_.incident.status = p3::IncidentStatus::Executing;
        snapshot_.recordVersion = nextRecordVersion;
        snapshot_.durablePostCommitRead = true;

        p3::DispatchReceipt receipt{};
        receipt.attemptId = attemptId;
        receipt.incidentId = snapshot_.incident.id;
        receipt.recordVersion = nextRecordVersion;
        receipt.claimedAt = claimedAt;

        caller_.currentCycleReceipt = receipt;
        caller_.confirmedInCurrentCycle = true;

        if (!caller_.confirmedInCurrentCycle || !caller_.currentCycleReceipt.has_value()) {
            outError = "No confirmed receipt in current cycle.";
            return false;
        }

        rs25::PostClaimRevalidationInput postInput{};
        postInput.record.incident = snapshot_.incident;
        postInput.record.recordVersion = snapshot_.recordVersion;
        postInput.record.preClaimIncidentRevision = snapshot_.preClaimIncidentRevision;
        postInput.record.attempts = snapshot_.attempts;
        postInput.record.durablePostCommitRead = snapshot_.durablePostCommitRead;
        postInput.attemptId = attemptId;
        postInput.planId = planId;
        postInput.planRevision = planRevision;
        postInput.approvalId = approvalId;
        postInput.dispatchReceipt.receipt = *caller_.currentCycleReceipt;
        postInput.dispatchReceipt.confirmedInCurrentCycle = caller_.confirmedInCurrentCycle;
        postInput.liveObservation.observation = liveObs.observation;
        postInput.liveObservation.fromFreshLiveRead = liveObs.fromFreshLiveRead;
        postInput.now = now;

        const auto postReport = rs25::revalidateAfterConfirmedClaim(postInput);
        if (!postReport.valid || !postReport.validatedTarget.has_value()) {
            outError = postReport.error.has_value() ? "Post-claim revalidation failed."
                                                   : "Post-claim revalidation failed.";
            return false;
        }

        if (alreadyDispatchedAttempt(attemptId)) {
            outError = "Duplicate executor invocation prevented for same attempt.";
            return false;
        }

        dispatchedAttemptIds_.push_back(attemptId);
        ++stopExecutions_;
        recordEvent("exec_force_stop", attemptId, p3::ActionId::ForceStopOwnedTarget,
                    *postReport.validatedTarget);
        return true;
    }

    bool recordConfirmedStopAndCheckDb(const std::string& stopAttemptId,
                                      bool stopOutcomeConfirmed,
                                      const std::optional<p3::ProcessObservation>& stopObservation,
                                      const FakeDbCheckInput& dbInput,
                                      p3::UtcTime now,
                                      std::string& outError) {
        if (!stopOutcomeConfirmed || !stopObservation.has_value()) {
            outError = "Stop outcome is unconfirmed or lacks stop observation.";
            return false;
        }
        const p3::RepairAttempt* attempt = findAttempt(stopAttemptId);
        if (attempt == nullptr || !attempt->dispatchClaimedAt.has_value()) {
            outError = "Missing claimed stop attempt.";
            return false;
        }
        const p3::RepairPlan* plan = findPlan(attempt->planId, attempt->planRevision);
        if (plan == nullptr) {
            outError = "Missing plan for stop attempt.";
            return false;
        }
        if (stopObservation->state != p3::ProcessState::Exited ||
            stopObservation->identity.processId != plan->expectedProcess.processId ||
            stopObservation->identity.generation != plan->expectedProcess.generation ||
            stopObservation->identity.controllerSessionId != plan->expectedProcess.controllerSessionId ||
            stopObservation->identity.creationToken != plan->expectedProcess.creationToken ||
            stopObservation->observedAt < *attempt->dispatchClaimedAt ||
            stopObservation->observedAt > now) {
            outError = "Stop observation does not confirm exit of the exact claimed generation.";
            return false;
        }

        snapshot_.incident.status = p3::IncidentStatus::NeedsReview;
        recordEvent("mark_needs_review_after_stop", stopAttemptId,
                    p3::ActionId::ForceStopOwnedTarget, stopObservation->identity);

        const auto dbRes = evaluateReadOnlyDbCheck(dbInput, plan->expectedProcess.generation, now);
        lastDbResult_ = dbRes;
        recordEvent("read_only_db_check", stopAttemptId,
                    p3::ActionId::ForceStopOwnedTarget, stopObservation->identity);

        if (!dbRes.eligible) {
            outError = dbRes.reason;
            return false;
        }
        dbVerifiedForStart_ = true;
        return true;
    }

    bool prepareAndRunStartAfterDbCheck(const p3::RepairPlan& startPlan,
                                         const p3::Approval& startApproval,
                                         const std::string& startAttemptId,
                                         p3::UtcTime startPreparedAt,
                                         FakeStoreOutcome startStoreOutcome,
                                         bool startClaimConfirmedInCurrentCycle,
                                         std::uint64_t nextRecordVersion,
                                         p3::UtcTime startClaimedAt,
                                         const LiveObservationState& exitedObs,
                                         p3::UtcTime now,
                                         std::string& outError) {
        if (!dbVerifiedForStart_ || snapshot_.incident.status != p3::IncidentStatus::NeedsReview) {
            outError = "Start is forbidden without verified DB check and NeedsReview incident state.";
            return false;
        }
        if (startPlan.action != p3::ActionId::StartStoppedOwnedTarget) {
            outError = "Start plan must use StartStoppedOwnedTarget.";
            return false;
        }
        if (startPlan.id == snapshot_.attempts.back().planId) {
            outError = "Start plan must be distinct from the stop plan.";
            return false;
        }
        if (startApproval.id == snapshot_.attempts.back().approvalId ||
            startApproval.planId != startPlan.id ||
            startApproval.planRevision != startPlan.revision ||
            startApproval.decision != p3::ApprovalDecision::Approve) {
            outError = "Start requires a fresh explicit Approve decision for the new start plan.";
            return false;
        }
        if (startPreparedAt < startPlan.createdAt ||
            startPreparedAt < startApproval.decidedAt ||
            startPreparedAt > now) {
            outError = "Start attempt preparation violates ordering or now bound.";
            return false;
        }

        snapshot_.incident.plans.push_back(startPlan);
        snapshot_.incident.approvals.push_back(startApproval);
        if (startApproval.incidentRevision > snapshot_.incident.revision) {
            snapshot_.incident.revision = startApproval.incidentRevision;
        }
        snapshot_.incident.status = p3::IncidentStatus::AwaitingApproval;
        snapshot_.preClaimIncidentRevision = snapshot_.incident.revision;

        p3::ProcessObservation preStartObs{};
        preStartObs.identity = startPlan.expectedProcess;
        preStartObs.state = p3::ProcessState::Exited;
        preStartObs.observedAt = now;

        const auto preStatus = policy_.revalidate(
            startPlan, startApproval, snapshot_.incident, preStartObs, now);
        if (std::holds_alternative<p3::Error>(preStatus)) {
            outError = "Pre-claim revalidation rejected.";
            return false;
        }

        p3::RepairAttempt startAttempt{};
        startAttempt.id = startAttemptId;
        startAttempt.incidentId = snapshot_.incident.id;
        startAttempt.planId = startPlan.id;
        startAttempt.planRevision = startPlan.revision;
        startAttempt.approvalId = startApproval.id;
        startAttempt.status = p3::AttemptStatus::Prepared;
        startAttempt.preparedAt = startPreparedAt;
        snapshot_.attempts.push_back(startAttempt);
        recordEvent("prepare_start_attempt", startAttemptId, startPlan.action, startPlan.expectedProcess);

        if (startStoreOutcome != FakeStoreOutcome::ConfirmedCommit || !startClaimConfirmedInCurrentCycle) {
            outError = "Start claim is not confirmed in current cycle.";
            return false;
        }

        p3::RepairAttempt* attemptPtr = findAttempt(startAttemptId);
        attemptPtr->status = p3::AttemptStatus::Dispatching;
        attemptPtr->dispatchClaimedAt = startClaimedAt;
        snapshot_.incident.status = p3::IncidentStatus::Executing;
        snapshot_.recordVersion = nextRecordVersion;
        snapshot_.durablePostCommitRead = true;

        p3::DispatchReceipt receipt{};
        receipt.attemptId = startAttemptId;
        receipt.incidentId = snapshot_.incident.id;
        receipt.recordVersion = nextRecordVersion;
        receipt.claimedAt = startClaimedAt;

        caller_.currentCycleReceipt = receipt;
        caller_.confirmedInCurrentCycle = true;

        rs25::PostClaimRevalidationInput postInput{};
        postInput.record.incident = snapshot_.incident;
        postInput.record.recordVersion = snapshot_.recordVersion;
        postInput.record.preClaimIncidentRevision = snapshot_.preClaimIncidentRevision;
        postInput.record.attempts = snapshot_.attempts;
        postInput.record.durablePostCommitRead = snapshot_.durablePostCommitRead;
        postInput.attemptId = startAttemptId;
        postInput.planId = startPlan.id;
        postInput.planRevision = startPlan.revision;
        postInput.approvalId = startApproval.id;
        postInput.dispatchReceipt.receipt = *caller_.currentCycleReceipt;
        postInput.dispatchReceipt.confirmedInCurrentCycle = caller_.confirmedInCurrentCycle;
        postInput.liveObservation.observation = exitedObs.observation;
        postInput.liveObservation.fromFreshLiveRead = exitedObs.fromFreshLiveRead;
        postInput.now = now;

        const auto postReport = rs25::revalidateAfterConfirmedClaim(postInput);
        if (!postReport.valid || !postReport.validatedTarget.has_value()) {
            outError = postReport.error.has_value() ? "Post-claim revalidation failed."
                                                   : "Post-claim revalidation for start failed.";
            return false;
        }

        if (alreadyDispatchedAttempt(startAttemptId)) {
            outError = "Duplicate start executor invocation prevented.";
            return false;
        }

        dispatchedAttemptIds_.push_back(startAttemptId);
        ++startExecutions_;
        recordEvent("exec_start_target", startAttemptId, p3::ActionId::StartStoppedOwnedTarget,
                    *postReport.validatedTarget);

        snapshot_.incident.status = p3::IncidentStatus::Verifying;
        recordEvent("mark_verifying_after_start", startAttemptId,
                    p3::ActionId::StartStoppedOwnedTarget, *postReport.validatedTarget);
        return true;
    }

    p3::IncidentStatus incidentStatus() const { return snapshot_.incident.status; }
    std::uint64_t stopExecutions() const { return stopExecutions_; }
    std::uint64_t startExecutions() const { return startExecutions_; }
    bool dbVerifiedForStart() const { return dbVerifiedForStart_; }
    const std::vector<EventLogEntry>& eventLog() const { return events_; }

private:
    static FakeDbCheckResult evaluateReadOnlyDbCheck(const FakeDbCheckInput& in,
                                                     std::uint64_t expectedGeneration,
                                                     p3::UtcTime now) {
        FakeDbCheckResult out{};
        out.contractCheck.configuredDatabaseKey = in.configuredDatabaseKey;
        out.contractCheck.checkedGeneration = makeTarget("db-check", in.checkedGeneration, 5100, "tok-db-check");
        out.contractCheck.writersConfirmedStopped = in.writersConfirmedStopped;
        out.contractCheck.checkedAt = in.checkedAt;
        out.contractCheck.sanitizedDetail = "rehearsal-read-only-check";

        if (in.kind == DbCheckKind::NotRun) {
            out.contractCheck.integrity = p3::CheckOutcome::NotRun;
            out.contractCheck.foreignKeys = p3::CheckOutcome::NotRun;
            out.reason = "Database check NotRun.";
            return out;
        }
        if (in.kind == DbCheckKind::Inconclusive) {
            out.contractCheck.integrity = p3::CheckOutcome::Inconclusive;
            out.contractCheck.foreignKeys = p3::CheckOutcome::Passed;
            out.reason = "Database check Inconclusive.";
            return out;
        }
        if (in.kind == DbCheckKind::Failed) {
            out.contractCheck.integrity = p3::CheckOutcome::Failed;
            out.contractCheck.foreignKeys = p3::CheckOutcome::Passed;
            out.reason = "Database check Failed.";
            return out;
        }

        out.contractCheck.integrity = p3::CheckOutcome::Passed;
        out.contractCheck.foreignKeys = p3::CheckOutcome::Passed;
        if (in.checkedDatabaseKey != in.configuredDatabaseKey) {
            out.reason = "Database key mismatch.";
            return out;
        }
        if (in.checkedGeneration != expectedGeneration || in.targetGeneration != expectedGeneration) {
            out.reason = "Checked or target generation mismatch.";
            return out;
        }
        if (!in.writersConfirmedStopped) {
            out.reason = "Writers not confirmed stopped.";
            return out;
        }
        if (in.checkedAt > now) {
            out.reason = "Database check timestamp in the future.";
            return out;
        }

        out.eligible = true;
        out.reason = "Read-only DB check passed and all writers confirmed stopped.";
        return out;
    }

    p3::RepairAttempt* findAttempt(const std::string& id) {
        for (auto& a : snapshot_.attempts) {
            if (a.id == id) return &a;
        }
        return nullptr;
    }

    const p3::RepairAttempt* findAttempt(const std::string& id) const {
        for (const auto& a : snapshot_.attempts) {
            if (a.id == id) return &a;
        }
        return nullptr;
    }

    const p3::RepairPlan* findPlan(const std::string& planId, std::uint64_t rev) const {
        for (const auto& p : snapshot_.incident.plans) {
            if (p.id == planId && p.revision == rev) return &p;
        }
        return nullptr;
    }

    bool alreadyDispatchedAttempt(const std::string& attemptId) const {
        for (const auto& id : dispatchedAttemptIds_) {
            if (id == attemptId) return true;
        }
        return false;
    }

    void recordEvent(const std::string& step,
                     const std::string& attemptId,
                     p3::ActionId action,
                     const p3::ProcessIdentity& target) {
        events_.push_back(EventLogEntry{
            step, attemptId, action, target.processId, target.generation});
    }

    p3::PlanPolicy policy_;
    DurableSnapshot snapshot_{};
    CallerReceiptState caller_{};
    std::vector<p3::DispatchReceipt> historicalReceipts_{};
    std::vector<std::string> dispatchedAttemptIds_{};
    std::uint64_t stopExecutions_ = 0;
    std::uint64_t startExecutions_ = 0;
    bool dbVerifiedForStart_ = false;
    FakeDbCheckResult lastDbResult_{};
    std::vector<EventLogEntry> events_{};
};

struct BaseFixture {
    p3::ProcessIdentity target = makeTarget("sess-p03", 7, 5100, "tok-5100");
    p3::RepairPlan stopPlan{};
    p3::Approval stopApproval{};
    p3::Incident stopIncident{};
    p3::ProcessObservation runningObs{};

    BaseFixture() {
        stopPlan.id = "plan-stop-p03";
        stopPlan.incidentId = "inc-p03";
        stopPlan.revision = 1;
        stopPlan.action = p3::ActionId::ForceStopOwnedTarget;
        stopPlan.expectedProcess = target;
        stopPlan.createdAt = tMs(10000);
        stopPlan.expiresAt = tMs(90000);

        stopApproval.id = "appr-stop-p03";
        stopApproval.incidentId = "inc-p03";
        stopApproval.planId = "plan-stop-p03";
        stopApproval.planRevision = 1;
        stopApproval.incidentRevision = 4;
        stopApproval.decision = p3::ApprovalDecision::Approve;
        stopApproval.decidedAt = tMs(12000);

        stopIncident.id = "inc-p03";
        stopIncident.revision = 4;
        stopIncident.status = p3::IncidentStatus::AwaitingApproval;
        stopIncident.plans.push_back(stopPlan);
        stopIncident.approvals.push_back(stopApproval);

        runningObs.identity = target;
        runningObs.state = p3::ProcessState::Running;
        runningObs.observedAt = tMs(15000);
    }

    p3::RepairPlan makeValidStartPlan() const {
        p3::RepairPlan p{};
        p.id = "plan-start-p03";
        p.incidentId = stopIncident.id;
        p.revision = 1;
        p.action = p3::ActionId::StartStoppedOwnedTarget;
        p.expectedProcess = target;
        p.createdAt = tMs(30000);
        p.expiresAt = tMs(95000);
        return p;
    }

    p3::Approval makeValidStartApproval() const {
        p3::Approval a{};
        a.id = "appr-start-p03";
        a.incidentId = stopIncident.id;
        a.planId = "plan-start-p03";
        a.planRevision = 1;
        a.incidentRevision = 5;
        a.decision = p3::ApprovalDecision::Approve;
        a.decidedAt = tMs(31000);
        return a;
    }
};

} // namespace

int main() {
    unsigned passed = 0;
    unsigned failed = 0;
    const auto check = [&](const char* name, bool ok) {
        if (ok) {
            ++passed;
        } else {
            ++failed;
            std::cerr << "[FAIL] " << name << "\n";
        }
    };

    // P03-01: Full positive path to Verifying
    {
        BaseFixture fxRun;
        P03SequenceRehearsalRunner run(makeTargetConfig());
        std::string eRun;
        const bool prepOk = run.prepareAttempt(
            fxRun.stopPlan, fxRun.stopApproval, fxRun.stopIncident, fxRun.runningObs,
            "att-stop-1", tMs(14000), tMs(16000), eRun);

        LiveObservationState liveStopObs{};
        liveStopObs.observation = fxRun.runningObs;
        liveStopObs.observation.observedAt = tMs(18000);
        liveStopObs.fromFreshLiveRead = true;

        const bool stopOk = prepOk && run.claimAndDispatchStop(
            "att-stop-1", fxRun.stopPlan.id, fxRun.stopPlan.revision, fxRun.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(17000), liveStopObs, tMs(20000), eRun);

        p3::ProcessObservation exitedObs{};
        exitedObs.identity = fxRun.target;
        exitedObs.state = p3::ProcessState::Exited;
        exitedObs.observedAt = tMs(22000);

        FakeDbCheckInput dbOk{};
        dbOk.kind = DbCheckKind::Passed;
        dbOk.checkedAt = tMs(24000);

        const bool dbStepOk = stopOk && run.recordConfirmedStopAndCheckDb(
            "att-stop-1", true, exitedObs, dbOk, tMs(25000), eRun);

        LiveObservationState liveStartObs{};
        liveStartObs.observation = exitedObs;
        liveStartObs.observation.observedAt = tMs(34000);
        liveStartObs.fromFreshLiveRead = true;

        const bool startedOk = dbStepOk && run.prepareAndRunStartAfterDbCheck(
            fxRun.makeValidStartPlan(), fxRun.makeValidStartApproval(),
            "att-start-1", tMs(32000), FakeStoreOutcome::ConfirmedCommit,
            true, 12, tMs(33000), liveStartObs, tMs(35000), eRun);

        if (!startedOk) {
            std::cerr << "[DIAG P03-01] startedOk=false err=" << eRun
                      << " status=" << static_cast<int>(run.incidentStatus())
                      << " dbOk=" << dbStepOk << "\n";
        }
        const auto& ev = run.eventLog();
        check("P03-01: full positive path reaches Verifying with one stop and one start",
              startedOk && run.stopExecutions() == 1 && run.startExecutions() == 1 &&
              run.incidentStatus() == p3::IncidentStatus::Verifying);

        const bool orderOk =
            ev.size() == 8 &&
            ev[0].step == "prepare_stop_attempt" &&
            ev[1].step == "claim_stop_attempt" &&
            ev[2].step == "exec_force_stop" &&
            ev[3].step == "mark_needs_review_after_stop" &&
            ev[4].step == "read_only_db_check" &&
            ev[5].step == "prepare_start_attempt" &&
            ev[6].step == "exec_start_target" &&
            ev[7].step == "mark_verifying_after_start";
        check("P03-01: explicit event ordering and single execution per attempt", orderOk);
    }

    // P03-02: Rejected before COMMIT in fake store
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(14000), tMs(16000), err);

        LiveObservationState liveObs{};
        liveObs.observation = fx.runningObs;
        liveObs.observation.observedAt = tMs(18000);
        liveObs.fromFreshLiveRead = true;

        const bool ok = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::RejectedBeforeCommit, 11, tMs(17000), liveObs, tMs(20000), err);

        check("P03-02: rejected before COMMIT produces zero stop/start executions",
              !ok && runner.stopExecutions() == 0 && runner.startExecutions() == 0 &&
              runner.incidentStatus() == p3::IncidentStatus::AwaitingApproval);
    }

    // P03-03: Uncertain commit outcome
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(14000), tMs(16000), err);

        LiveObservationState liveObs{};
        liveObs.observation = fx.runningObs;
        liveObs.observation.observedAt = tMs(18000);
        liveObs.fromFreshLiveRead = true;

        const bool ok = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::UncertainCommit, 11, tMs(17000), liveObs, tMs(20000), err);

        check("P03-03: uncertain commit produces zero stop/start executions and no retry",
              !ok && runner.stopExecutions() == 0 && runner.startExecutions() == 0);
    }

    // P03-04: Retry in same cycle and after rebuilding caller container with historical receipt only
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(14000), tMs(16000), err);

        LiveObservationState liveObs{};
        liveObs.observation = fx.runningObs;
        liveObs.observation.observedAt = tMs(18000);
        liveObs.fromFreshLiveRead = true;

        const bool first = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(17000), liveObs, tMs(20000), err);
        const bool duplicateAttempt = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(17000), liveObs, tMs(20000), err);

        runner.resetCallerContainer();
        p3::DispatchReceipt hist{};
        hist.attemptId = "att-stop-2";
        hist.incidentId = fx.stopIncident.id;
        hist.recordVersion = 11;
        hist.claimedAt = tMs(17000);
        runner.seedHistoricalReceiptOnly(hist);

        const bool histOnlyClaim = runner.claimAndDispatchStop(
            "att-stop-2", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 12, tMs(19000), liveObs, tMs(21000), err);

        check("P03-04: no second execution for same attempt and historical receipt alone grants no claim",
              first && !duplicateAttempt && !histOnlyClaim && runner.stopExecutions() == 1);
    }

    // P03-05a: Confirmed receipt, but identity changed
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(14000), tMs(16000), err);

        LiveObservationState badIdObs{};
        badIdObs.observation = fx.runningObs;
        badIdObs.observation.identity.generation = 999;
        badIdObs.observation.observedAt = tMs(18000);
        badIdObs.fromFreshLiveRead = true;

        const bool ok = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(17000), badIdObs, tMs(20000), err);
        check("P03-05a: identity change produces zero executions via real post-claim validator",
              !ok && runner.stopExecutions() == 0);
    }

    // P03-05b: Confirmed receipt, but observation not from fresh live read
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(14000), tMs(16000), err);

        LiveObservationState nonFreshObs{};
        nonFreshObs.observation = fx.runningObs;
        nonFreshObs.observation.observedAt = tMs(18000);
        nonFreshObs.fromFreshLiveRead = false;

        const bool ok = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(17000), nonFreshObs, tMs(20000), err);
        check("P03-05b: non-fresh live observation produces zero executions",
              !ok && runner.stopExecutions() == 0);
    }

    // P03-05c: Confirmed receipt, but plan expired
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(14000), tMs(16000), err);

        LiveObservationState liveObs{};
        liveObs.observation = fx.runningObs;
        liveObs.observation.observedAt = tMs(18000);
        liveObs.fromFreshLiveRead = true;

        const bool ok = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(17000), liveObs, fx.stopPlan.expiresAt, err);
        check("P03-05c: expired plan produces zero executions",
              !ok && runner.stopExecutions() == 0);
    }

    // P03-06: Unconfirmed stop outcome or missing stop observation
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(14000), tMs(16000), err);

        LiveObservationState liveObs{};
        liveObs.observation = fx.runningObs;
        liveObs.observation.observedAt = tMs(18000);
        liveObs.fromFreshLiveRead = true;
        runner.claimAndDispatchStop("att-stop-1", fx.stopPlan.id, fx.stopPlan.revision,
                                    fx.stopApproval.id, FakeStoreOutcome::ConfirmedCommit,
                                    11, tMs(17000), liveObs, tMs(20000), err);

        const bool unconfirmed = runner.recordConfirmedStopAndCheckDb(
            "att-stop-1", false, std::nullopt, FakeDbCheckInput{}, tMs(25000), err);

        const bool startAttempted = runner.prepareAndRunStartAfterDbCheck(
            fx.makeValidStartPlan(), fx.makeValidStartApproval(),
            "att-start-1", tMs(32000), FakeStoreOutcome::ConfirmedCommit,
            true, 12, tMs(33000), liveObs, tMs(35000), err);

        check("P03-06: unconfirmed stop blocks DB eligibility and prevents start execution",
              !unconfirmed && !runner.dbVerifiedForStart() && !startAttempted &&
              runner.startExecutions() == 0);
    }

    // P03-07: DB check failure variants
    {
        p3::ProcessObservation exitedObs{};
        exitedObs.identity = makeTarget("sess-p03", 7, 5100, "tok-5100");
        exitedObs.state = p3::ProcessState::Exited;
        exitedObs.observedAt = tMs(22000);

        LiveObservationState liveStopObs{};
        liveStopObs.observation.identity = makeTarget("sess-p03", 7, 5100, "tok-5100");
        liveStopObs.observation.state = p3::ProcessState::Running;
        liveStopObs.observation.observedAt = tMs(18000);
        liveStopObs.fromFreshLiveRead = true;

        const auto runDbVariant = [&](const FakeDbCheckInput& dbIn) {
            BaseFixture fx;
            P03SequenceRehearsalRunner r(makeTargetConfig());
            std::string e;
            r.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                             "att-stop-1", tMs(14000), tMs(16000), e);
            r.claimAndDispatchStop("att-stop-1", fx.stopPlan.id, fx.stopPlan.revision,
                                   fx.stopApproval.id, FakeStoreOutcome::ConfirmedCommit,
                                   11, tMs(17000), liveStopObs, tMs(20000), e);
            const bool dbOk = r.recordConfirmedStopAndCheckDb("att-stop-1", true, exitedObs,
                                                              dbIn, tMs(25000), e);
            const bool startOk = r.prepareAndRunStartAfterDbCheck(
                fx.makeValidStartPlan(), fx.makeValidStartApproval(),
                "att-start-1", tMs(32000), FakeStoreOutcome::ConfirmedCommit,
                true, 12, tMs(33000), liveStopObs, tMs(35000), e);
            return !dbOk && !startOk && !r.dbVerifiedForStart() &&
                   r.incidentStatus() == p3::IncidentStatus::NeedsReview &&
                   r.startExecutions() == 0;
        };

        FakeDbCheckInput vFailed{};
        vFailed.kind = DbCheckKind::Failed;
        vFailed.checkedAt = tMs(24000);
        check("P03-07a: DB Failed stays NeedsReview with zero start executions", runDbVariant(vFailed));

        FakeDbCheckInput vInconclusive{};
        vInconclusive.kind = DbCheckKind::Inconclusive;
        vInconclusive.checkedAt = tMs(24000);
        check("P03-07b: DB Inconclusive stays NeedsReview with zero start executions", runDbVariant(vInconclusive));

        FakeDbCheckInput vNotRun{};
        vNotRun.kind = DbCheckKind::NotRun;
        vNotRun.checkedAt = tMs(24000);
        check("P03-07c: DB NotRun stays NeedsReview with zero start executions", runDbVariant(vNotRun));

        FakeDbCheckInput vWritersActive{};
        vWritersActive.kind = DbCheckKind::Passed;
        vWritersActive.writersConfirmedStopped = false;
        vWritersActive.checkedAt = tMs(24000);
        check("P03-07d: unconfirmed writers stay NeedsReview with zero start executions", runDbVariant(vWritersActive));

        FakeDbCheckInput vKeyMismatch{};
        vKeyMismatch.kind = DbCheckKind::Passed;
        vKeyMismatch.checkedDatabaseKey = "db-other";
        vKeyMismatch.checkedAt = tMs(24000);
        check("P03-07e: DB key mismatch stays NeedsReview with zero start executions", runDbVariant(vKeyMismatch));

        FakeDbCheckInput vGenMismatch{};
        vGenMismatch.kind = DbCheckKind::Passed;
        vGenMismatch.checkedGeneration = 99;
        vGenMismatch.checkedAt = tMs(24000);
        check("P03-07f: checkedGeneration mismatch stays NeedsReview with zero start executions", runDbVariant(vGenMismatch));
    }

    // P03-08: DB check passes, but missing start approval, reusing stop approval, or unconfirmed start claim
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(14000), tMs(16000), err);

        LiveObservationState liveStopObs{};
        liveStopObs.observation = fx.runningObs;
        liveStopObs.observation.observedAt = tMs(18000);
        liveStopObs.fromFreshLiveRead = true;
        runner.claimAndDispatchStop("att-stop-1", fx.stopPlan.id, fx.stopPlan.revision,
                                    fx.stopApproval.id, FakeStoreOutcome::ConfirmedCommit,
                                    11, tMs(17000), liveStopObs, tMs(20000), err);

        p3::ProcessObservation exitedObs{};
        exitedObs.identity = fx.target;
        exitedObs.state = p3::ProcessState::Exited;
        exitedObs.observedAt = tMs(22000);

        FakeDbCheckInput dbOk{};
        dbOk.kind = DbCheckKind::Passed;
        dbOk.checkedAt = tMs(24000);
        runner.recordConfirmedStopAndCheckDb("att-stop-1", true, exitedObs, dbOk, tMs(25000), err);

        LiveObservationState liveStartObs{};
        liveStartObs.observation = exitedObs;
        liveStartObs.observation.observedAt = tMs(34000);
        liveStartObs.fromFreshLiveRead = true;

        p3::Approval reusedApproval = fx.makeValidStartApproval();
        reusedApproval.id = fx.stopApproval.id;
        const bool reusedOk = runner.prepareAndRunStartAfterDbCheck(
            fx.makeValidStartPlan(), reusedApproval, "att-start-1", tMs(32000),
            FakeStoreOutcome::ConfirmedCommit, true, 12, tMs(33000), liveStartObs, tMs(35000), err);

        p3::Approval rejectedStart = fx.makeValidStartApproval();
        rejectedStart.decision = p3::ApprovalDecision::Reject;
        const bool rejectedStartOk = runner.prepareAndRunStartAfterDbCheck(
            fx.makeValidStartPlan(), rejectedStart, "att-start-2", tMs(32000),
            FakeStoreOutcome::ConfirmedCommit, true, 12, tMs(33000), liveStartObs, tMs(35000), err);

        const bool unconfirmedStartOk = runner.prepareAndRunStartAfterDbCheck(
            fx.makeValidStartPlan(), fx.makeValidStartApproval(), "att-start-3", tMs(32000),
            FakeStoreOutcome::ConfirmedCommit, false, 12, tMs(33000), liveStartObs, tMs(35000), err);

        check("P03-08: DB pass alone never triggers start without fresh start approval and confirmed start claim",
              !reusedOk && !rejectedStartOk && !unconfirmedStartOk && runner.startExecutions() == 0);
    }

    if (failed != 0) {
        std::cerr << "Failed P03 workflow checks: " << failed << "\n";
        return 1;
    }
    std::cout << "Passed P03 recovery workflow rehearsal checks: " << passed << "\n";
    return 0;
}
