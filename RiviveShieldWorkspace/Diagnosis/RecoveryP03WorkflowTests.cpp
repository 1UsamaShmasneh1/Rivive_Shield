#include "PostClaimRevalidation.h"
#include "PlanPolicyTestProof.h"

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
    cfg.bookingDatabasePath = "db-bookings-prod";
    return cfg;
}

bool sameProcessIdentity(const p3::ProcessIdentity& a, const p3::ProcessIdentity& b) {
    return a.controllerSessionId == b.controllerSessionId &&
           a.generation == b.generation && a.processId == b.processId &&
           a.creationToken == b.creationToken;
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
    std::string checkedDatabaseKey = "db-bookings-prod";
    p3::ProcessIdentity checkedIdentity = makeTarget("sess-p03", 7, 5100, "tok-5100");
    bool writersConfirmedStopped = true;
    p3::UtcTime checkedAt = tMs(0);
};

struct FakeDbCheckResult {
    bool eligible = false;
    p3::DatabaseCheck contractCheck{};
    std::string reason{};
};

struct FakeStartConfirmation {
    std::string attemptId;
    bool outcomeConfirmed;
    p3::ProcessObservation runningObservation;
};

struct PendingFakeStart {
    std::string attemptId;
    p3::ProcessIdentity stoppedIdentity;
    p3::UtcTime issuedAt;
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

    P03SequenceRehearsalRunner(const p3::TargetConfiguration& cfg, DurableSnapshot saved)
        : policy_(cfg), snapshot_(std::move(saved)) {}

    DurableSnapshot persistedSnapshot() const { return snapshot_; }

    std::optional<p3::DispatchReceipt> receiptForHistory() const {
        return caller_.currentCycleReceipt;
    }

    bool considerHistoricalStopReceipt(const p3::DispatchReceipt& historical,
                                       const std::string& planId,
                                       std::uint64_t planRevision,
                                       const std::string& approvalId,
                                       const LiveObservationState& liveObs,
                                       p3::UtcTime now,
                                       std::string& outError) {
        // A historical receipt never populates the caller's current-cycle authority.
        return dispatchClaimedStop(historical.attemptId, planId, planRevision, approvalId,
                                   historical, false, liveObs, now, outError);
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
        ++snapshot_.incident.revision;
        snapshot_.recordVersion = nextRecordVersion;
        snapshot_.durablePostCommitRead = true;

        p3::DispatchReceipt receipt{};
        receipt.attemptId = attemptId;
        receipt.incidentId = snapshot_.incident.id;
        receipt.recordVersion = nextRecordVersion;
        receipt.claimedAt = claimedAt;

        caller_.currentCycleReceipt = receipt;
        caller_.confirmedInCurrentCycle = true;

        return dispatchClaimedStop(attemptId, planId, planRevision, approvalId,
                                   *caller_.currentCycleReceipt, caller_.confirmedInCurrentCycle,
                                   liveObs, now, outError);
    }

private:
    bool dispatchClaimedStop(const std::string& attemptId,
                             const std::string& planId,
                             std::uint64_t planRevision,
                             const std::string& approvalId,
                             const p3::DispatchReceipt& receipt,
                             bool confirmedInCurrentCycle,
                             const LiveObservationState& liveObs,
                             p3::UtcTime now,
                             std::string& outError) {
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
        postInput.dispatchReceipt.receipt = receipt;
        postInput.dispatchReceipt.confirmedInCurrentCycle = confirmedInCurrentCycle;
        postInput.liveObservation.observation = liveObs.observation;
        postInput.liveObservation.fromFreshLiveRead = liveObs.fromFreshLiveRead;
        postInput.now = now;

        const auto postReport = rs25::revalidateAfterConfirmedClaim(postInput);
        if (!postReport.valid || !postReport.validatedTarget.has_value()) {
            outError = postReport.error.has_value() ? postReport.error->sanitizedMessage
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

public:
    bool recordConfirmedStopAndCheckDb(const std::string& stopAttemptId,
                                      bool stopOutcomeConfirmed,
                                      const std::optional<p3::ProcessObservation>& stopObservation,
                                      const FakeDbCheckInput& dbInput,
                                      p3::UtcTime now,
                                      std::string& outError) {
        dbVerifiedForStart_ = false;
        if (!stopOutcomeConfirmed || !stopObservation.has_value()) {
            outError = "Stop outcome is unconfirmed or lacks stop observation.";
            return false;
        }
        auto* attempt = findAttempt(stopAttemptId);
        if (!attempt || attempt->status != p3::AttemptStatus::Dispatching ||
            !attempt->dispatchClaimedAt || snapshot_.incident.status != p3::IncidentStatus::Executing) {
            outError = "Missing claimed stop attempt.";
            return false;
        }
        const p3::RepairPlan* plan = findPlan(attempt->planId, attempt->planRevision);
        if (!plan || plan->action != p3::ActionId::ForceStopOwnedTarget) {
            outError = "Missing plan for stop attempt.";
            return false;
        }
        if (stopObservation->state != p3::ProcessState::Exited || !stopObservation->controllerRequestedStop ||
            stopObservation->identity.processId != plan->expectedProcess.processId ||
            stopObservation->identity.generation != plan->expectedProcess.generation ||
            stopObservation->identity.controllerSessionId != plan->expectedProcess.controllerSessionId ||
            stopObservation->identity.creationToken != plan->expectedProcess.creationToken ||
            stopObservation->observedAt < *attempt->dispatchClaimedAt ||
            stopObservation->observedAt > now) {
            outError = "Stop observation does not confirm exit of the exact claimed generation.";
            return false;
        }

        attempt->status = p3::AttemptStatus::Succeeded;
        snapshot_.incident.status = p3::IncidentStatus::NeedsReview;
        ++snapshot_.incident.revision;
        recordEvent("mark_needs_review_after_stop", stopAttemptId,
                    p3::ActionId::ForceStopOwnedTarget, stopObservation->identity);

        const auto dbRes = evaluateReadOnlyDbCheck(dbInput, stopObservation->identity,
                                                   stopObservation->observedAt, now);
        lastDbResult_ = dbRes;
        snapshot_.incident.evidence.push_back({"stopped", stopObservation->observedAt,
                                               p3::EvidenceKind::Process, *stopObservation});
        snapshot_.incident.evidence.push_back({"audit", dbRes.contractCheck.checkedAt,
                                               p3::EvidenceKind::Database, dbRes.contractCheck});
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
        if (!sameProcessIdentity(startPlan.expectedProcess, lastDbResult_.contractCheck.checkedGeneration)) {
            outError = "Start target does not match the process covered by the DB check.";
            return false;
        }
        if (startPlan.action != p3::ActionId::StartStoppedOwnedTarget) {
            outError = "Start plan must use StartStoppedOwnedTarget.";
            return false;
        }
        if (startPlan.id == snapshot_.attempts.back().planId ||
            startPlan.revision <= snapshot_.attempts.back().planRevision) {
            outError = "Start plan must be distinct from the stop plan.";
            return false;
        }
        if (startApproval.id == snapshot_.attempts.back().approvalId ||
            startApproval.incidentRevision != snapshot_.incident.revision + 1 ||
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
        ++snapshot_.incident.revision;
        snapshot_.incident.status = p3::IncidentStatus::AwaitingApproval;
        snapshot_.preClaimIncidentRevision = snapshot_.incident.revision;

        p3::ProcessObservation preStartObs{};
        preStartObs.identity = startPlan.expectedProcess;
        preStartObs.state = p3::ProcessState::Exited;
        preStartObs.controllerRequestedStop = true;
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
        ++snapshot_.incident.revision;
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

        pendingStart_ = PendingFakeStart{startAttemptId, *postReport.validatedTarget, now};
        return true;
    }

    bool recordStartConfirmation(const std::optional<FakeStartConfirmation>& confirmation,
                                 p3::UtcTime now, std::string& outError) {
        if (!pendingStart_ || snapshot_.incident.status != p3::IncidentStatus::Executing ||
            !confirmation || !confirmation->outcomeConfirmed) {
            outError = "Start outcome has not been confirmed.";
            return false;
        }
        const auto& observed = confirmation->runningObservation;
        const auto& previous = pendingStart_->stoppedIdentity;
        if (confirmation->attemptId != pendingStart_->attemptId ||
            observed.state != p3::ProcessState::Running ||
            observed.identity.controllerSessionId != previous.controllerSessionId ||
            observed.identity.generation <= previous.generation ||
            observed.identity.processId == 0 || observed.identity.creationToken.empty() ||
            observed.identity.creationToken == previous.creationToken ||
            observed.observedAt < pendingStart_->issuedAt || observed.observedAt > now) {
            outError = "Start confirmation does not match the pending start and a new live generation.";
            return false;
        }

        auto* attempt = findAttempt(confirmation->attemptId);
        if (!attempt || attempt->status != p3::AttemptStatus::Dispatching) {
            outError = "No dispatching start attempt.";
            return false;
        }
        attempt->status = p3::AttemptStatus::Succeeded;
        recordEvent("confirm_start_target", confirmation->attemptId,
                    p3::ActionId::StartStoppedOwnedTarget, observed.identity);
        snapshot_.incident.status = p3::IncidentStatus::Verifying;
        ++snapshot_.incident.revision;
        recordEvent("mark_verifying_after_start", confirmation->attemptId,
                    p3::ActionId::StartStoppedOwnedTarget, observed.identity);
        pendingStart_.reset();
        return true;
    }

    p3::IncidentStatus incidentStatus() const { return snapshot_.incident.status; }
    std::uint64_t stopExecutions() const { return stopExecutions_; }
    std::uint64_t startExecutions() const { return startExecutions_; }
    bool dbVerifiedForStart() const { return dbVerifiedForStart_; }
    const std::vector<EventLogEntry>& eventLog() const { return events_; }

private:
    static FakeDbCheckResult evaluateReadOnlyDbCheck(const FakeDbCheckInput& in,
                                                     const p3::ProcessIdentity& stoppedIdentity,
                                                     p3::UtcTime stopConfirmedAt,
                                                     p3::UtcTime now) {
        FakeDbCheckResult out{};
        const std::string configuredDatabaseKey = "db-bookings-prod";
        out.contractCheck.configuredDatabaseKey = configuredDatabaseKey;
        out.contractCheck.checkedGeneration = in.checkedIdentity;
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
        if (in.checkedDatabaseKey != configuredDatabaseKey) {
            out.reason = "Database key mismatch.";
            return out;
        }
        if (!sameProcessIdentity(in.checkedIdentity, stoppedIdentity)) {
            out.reason = "DB check process identity mismatch.";
            return out;
        }
        if (!in.writersConfirmedStopped) {
            out.reason = "Writers not confirmed stopped.";
            return out;
        }
        if (in.checkedAt < stopConfirmedAt || in.checkedAt > now) {
            out.reason = "DB check timestamp outside the confirmed-stop interval.";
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
    std::optional<PendingFakeStart> pendingStart_{};
    std::vector<std::string> dispatchedAttemptIds_{};
    std::uint64_t stopExecutions_ = 0;
    std::uint64_t startExecutions_ = 0;
    bool dbVerifiedForStart_ = false;
    FakeDbCheckResult lastDbResult_{};
    std::vector<EventLogEntry> events_{};
};

// P02 requires two complete responses and the owned running lifetime.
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
        stopPlan.createdAt = tMs(2500);
        stopPlan.expiresAt = tMs(22500);

        stopApproval.id = "appr-stop-p03";
        stopApproval.incidentId = "inc-p03";
        stopApproval.planId = "plan-stop-p03";
        stopApproval.planRevision = 1;
        stopApproval.incidentRevision = 4;
        stopApproval.decision = p3::ApprovalDecision::Approve;
        stopApproval.decidedAt = tMs(3000);

        stopIncident.id = "inc-p03";
        stopIncident.revision = 4;
        stopIncident.status = p3::IncidentStatus::AwaitingApproval;
        rs13_test::supplyProof(stopIncident, stopPlan, makeTargetConfig().loopbackPort);
        stopIncident.plans.push_back(stopPlan);
        stopIncident.approvals.push_back(stopApproval);

        runningObs.identity = target;
        runningObs.state = p3::ProcessState::Running;
        runningObs.observedAt = tMs(3750);
    }

    p3::RepairPlan makeValidStartPlan() const {
        p3::RepairPlan p{};
        p.id = "plan-start-p03";
        p.incidentId = stopIncident.id;
        p.revision = 2;
        p.action = p3::ActionId::StartStoppedOwnedTarget;
        p.evidenceRefs = {"stopped", "audit"};
        p.explanation = "Start after confirmed exit and successful SQLite checks";
        p.expectedProcess = target;
        p.createdAt = tMs(7500);
        p.expiresAt = tMs(23750);
        return p;
    }

    p3::Approval makeValidStartApproval() const {
        p3::Approval a{};
        a.id = "appr-start-p03";
        a.incidentId = stopIncident.id;
        a.planId = "plan-start-p03";
        a.planRevision = 2;
        a.incidentRevision = 7;
        a.decision = p3::ApprovalDecision::Approve;
        a.decidedAt = tMs(7750);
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
            "att-stop-1", tMs(3500), tMs(4000), eRun);

        LiveObservationState liveStopObs{};
        liveStopObs.observation = fxRun.runningObs;
        liveStopObs.observation.observedAt = tMs(4500);
        liveStopObs.fromFreshLiveRead = true;

        const bool stopOk = prepOk && run.claimAndDispatchStop(
            "att-stop-1", fxRun.stopPlan.id, fxRun.stopPlan.revision, fxRun.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(4250), liveStopObs, tMs(5000), eRun);

        p3::ProcessObservation exitedObs{};
        exitedObs.identity = fxRun.target;
        exitedObs.state = p3::ProcessState::Exited;
        exitedObs.controllerRequestedStop = true;
        exitedObs.observedAt = tMs(5500);

        FakeDbCheckInput dbOk{};
        dbOk.kind = DbCheckKind::Passed;
        dbOk.checkedAt = tMs(6000);

        const bool dbStepOk = stopOk && run.recordConfirmedStopAndCheckDb(
            "att-stop-1", true, exitedObs, dbOk, tMs(6250), eRun);

        LiveObservationState liveStartObs{};
        liveStartObs.observation = exitedObs;
        liveStartObs.observation.observedAt = tMs(8500);
        liveStartObs.fromFreshLiveRead = true;

        const bool startedOk = dbStepOk && run.prepareAndRunStartAfterDbCheck(
            fxRun.makeValidStartPlan(), fxRun.makeValidStartApproval(),
            "att-start-1", tMs(8000), FakeStoreOutcome::ConfirmedCommit,
            true, 12, tMs(8250), liveStartObs, tMs(8750), eRun);

        if (!startedOk) {
            std::cerr << "[DIAG P03-01] startedOk=false err=" << eRun
                      << " status=" << static_cast<int>(run.incidentStatus())
                      << " dbOk=" << dbStepOk << "\n";
        }
        check("P03-01: start dispatch alone stays Executing",
              startedOk && run.startExecutions() == 1 &&
              run.incidentStatus() == p3::IncidentStatus::Executing);
        p3::ProcessObservation startedObservation{};
        startedObservation.identity = makeTarget("sess-p03", 8, 5101, "tok-5101");
        startedObservation.state = p3::ProcessState::Running;
        startedObservation.observedAt = tMs(9000);
        const FakeStartConfirmation matching{"att-start-1", true, startedObservation};
        const auto expectNoVerification = [&](const std::optional<FakeStartConfirmation>& result,
                                              const char* reason) {
            const auto eventsBefore = run.eventLog().size();
            eRun.clear();
            return startedOk && !run.recordStartConfirmation(result, tMs(9250), eRun) &&
                   eRun == reason && run.incidentStatus() == p3::IncidentStatus::Executing &&
                   run.startExecutions() == 1 && run.eventLog().size() == eventsBefore;
        };
        check("P03-01: absent confirmation does not reach Verifying",
              expectNoVerification(std::nullopt, "Start outcome has not been confirmed."));
        auto unknown = matching;
        unknown.outcomeConfirmed = false;
        check("P03-01: unknown outcome does not reach Verifying",
              expectNoVerification(unknown, "Start outcome has not been confirmed."));
        auto wrongAttempt = matching;
        wrongAttempt.attemptId = "other-attempt";
        check("P03-01: mismatched confirmation does not reach Verifying",
              expectNoVerification(wrongAttempt,
                  "Start confirmation does not match the pending start and a new live generation."));
        auto wrongIdentity = matching;
        wrongIdentity.runningObservation.identity.controllerSessionId = "other-session";
        check("P03-01: mismatched process does not reach Verifying",
              expectNoVerification(wrongIdentity,
                  "Start confirmation does not match the pending start and a new live generation."));
        const bool confirmed = startedOk && run.recordStartConfirmation(matching, tMs(9250), eRun);

        const auto& ev = run.eventLog();
        check("P03-01: matching confirmation reaches Verifying with one stop and one start",
              confirmed && run.stopExecutions() == 1 && run.startExecutions() == 1 &&
              run.incidentStatus() == p3::IncidentStatus::Verifying);
        const auto snapshot = run.persistedSnapshot();
        check("P03-01: only confirmed attempts succeed across distinct approval revisions",
              snapshot.incident.revision == 9 && snapshot.preClaimIncidentRevision == 7 &&
              snapshot.attempts.size() == 2 && snapshot.attempts[0].id == "att-stop-1" &&
              snapshot.attempts[0].status == p3::AttemptStatus::Succeeded &&
              snapshot.attempts[1].id == "att-start-1" &&
              snapshot.attempts[1].status == p3::AttemptStatus::Succeeded);

        const bool orderOk =
            ev.size() == 9 &&
            ev[0].step == "prepare_stop_attempt" &&
            ev[1].step == "claim_stop_attempt" &&
            ev[2].step == "exec_force_stop" &&
            ev[3].step == "mark_needs_review_after_stop" &&
            ev[4].step == "read_only_db_check" &&
            ev[5].step == "prepare_start_attempt" &&
            ev[6].step == "exec_start_target" &&
            ev[7].step == "confirm_start_target" &&
            ev[8].step == "mark_verifying_after_start";
        check("P03-01: explicit event ordering and single execution per attempt", orderOk);
    }

    // P03-02: Rejected before COMMIT in fake store
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(3500), tMs(4000), err);

        LiveObservationState liveObs{};
        liveObs.observation = fx.runningObs;
        liveObs.observation.observedAt = tMs(4500);
        liveObs.fromFreshLiveRead = true;

        const bool ok = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::RejectedBeforeCommit, 11, tMs(4250), liveObs, tMs(5000), err);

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
                              "att-stop-1", tMs(3500), tMs(4000), err);

        LiveObservationState liveObs{};
        liveObs.observation = fx.runningObs;
        liveObs.observation.observedAt = tMs(4500);
        liveObs.fromFreshLiveRead = true;

        const bool ok = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::UncertainCommit, 11, tMs(4250), liveObs, tMs(5000), err);

        check("P03-03: uncertain commit produces zero stop/start executions and no retry",
              !ok && runner.stopExecutions() == 0 && runner.startExecutions() == 0);
    }

    // P03-04: Same-cycle retry and separate restart rehearsal with persisted state only
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(3500), tMs(4000), err);

        LiveObservationState liveObs{};
        liveObs.observation = fx.runningObs;
        liveObs.observation.observedAt = tMs(4500);
        liveObs.fromFreshLiveRead = true;

        const bool first = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(4250), liveObs, tMs(5000), err);
        const bool duplicateAttempt = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(4250), liveObs, tMs(5000), err);

        check("P03-04a: no second execution in the same cycle",
              first && !duplicateAttempt && runner.stopExecutions() == 1);

        const auto history = runner.receiptForHistory();
        const auto saved = runner.persistedSnapshot();
        P03SequenceRehearsalRunner reopened(makeTargetConfig(), saved);
        auto afterRestart = liveObs;
        afterRestart.observation.observedAt = tMs(5125);
        err.clear();
        const bool replayed = history && reopened.considerHistoricalStopReceipt(
            *history, fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            afterRestart, tMs(5250), err);

        check("P03-04b: a matching historical receipt alone has no current-cycle authority",
              first && history && !replayed &&
              err == "Dispatch receipt is not confirmed in the current execution cycle." &&
              !reopened.receiptForHistory() && reopened.stopExecutions() == 0 &&
              reopened.startExecutions() == 0 && reopened.eventLog().empty() &&
              reopened.incidentStatus() == p3::IncidentStatus::Executing &&
              reopened.persistedSnapshot().recordVersion == saved.recordVersion);
    }

    // P03-05a: Confirmed receipt, but identity changed
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(3500), tMs(4000), err);

        LiveObservationState badIdObs{};
        badIdObs.observation = fx.runningObs;
        badIdObs.observation.identity.generation = 999;
        badIdObs.observation.observedAt = tMs(4500);
        badIdObs.fromFreshLiveRead = true;

        const bool ok = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(4250), badIdObs, tMs(5000), err);
        check("P03-05a: identity change produces zero executions via real post-claim validator",
              !ok && runner.stopExecutions() == 0);
    }

    // P03-05b: Confirmed receipt, but observation not from fresh live read
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(3500), tMs(4000), err);

        LiveObservationState nonFreshObs{};
        nonFreshObs.observation = fx.runningObs;
        nonFreshObs.observation.observedAt = tMs(4500);
        nonFreshObs.fromFreshLiveRead = false;

        const bool ok = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(4250), nonFreshObs, tMs(5000), err);
        check("P03-05b: non-fresh live observation produces zero executions",
              !ok && runner.stopExecutions() == 0);
    }

    // P03-05c: Confirmed receipt, but plan expired
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(3500), tMs(4000), err);

        LiveObservationState liveObs{};
        liveObs.observation = fx.runningObs;
        liveObs.observation.observedAt = tMs(4500);
        liveObs.fromFreshLiveRead = true;

        const bool ok = runner.claimAndDispatchStop(
            "att-stop-1", fx.stopPlan.id, fx.stopPlan.revision, fx.stopApproval.id,
            FakeStoreOutcome::ConfirmedCommit, 11, tMs(4250), liveObs, fx.stopPlan.expiresAt, err);
        check("P03-05c: expired plan produces zero executions",
              !ok && runner.stopExecutions() == 0);
    }

    // P03-06: Unconfirmed stop outcome or missing stop observation
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(3500), tMs(4000), err);

        LiveObservationState liveObs{};
        liveObs.observation = fx.runningObs;
        liveObs.observation.observedAt = tMs(4500);
        liveObs.fromFreshLiveRead = true;
        runner.claimAndDispatchStop("att-stop-1", fx.stopPlan.id, fx.stopPlan.revision,
                                    fx.stopApproval.id, FakeStoreOutcome::ConfirmedCommit,
                                    11, tMs(4250), liveObs, tMs(5000), err);

        const bool unconfirmed = runner.recordConfirmedStopAndCheckDb(
            "att-stop-1", false, std::nullopt, FakeDbCheckInput{}, tMs(6250), err);

        const bool startAttempted = runner.prepareAndRunStartAfterDbCheck(
            fx.makeValidStartPlan(), fx.makeValidStartApproval(),
            "att-start-1", tMs(8000), FakeStoreOutcome::ConfirmedCommit,
            true, 12, tMs(8250), liveObs, tMs(8750), err);

        check("P03-06: unconfirmed stop blocks DB eligibility and prevents start execution",
              !unconfirmed && !runner.dbVerifiedForStart() && !startAttempted &&
              runner.startExecutions() == 0);
    }

    // P03-07: DB check failure variants
    {
        p3::ProcessObservation exitedObs{};
        exitedObs.identity = makeTarget("sess-p03", 7, 5100, "tok-5100");
        exitedObs.state = p3::ProcessState::Exited;
        exitedObs.controllerRequestedStop = true;
        exitedObs.observedAt = tMs(5500);

        LiveObservationState liveStopObs{};
        liveStopObs.observation.identity = makeTarget("sess-p03", 7, 5100, "tok-5100");
        liveStopObs.observation.state = p3::ProcessState::Running;
        liveStopObs.observation.observedAt = tMs(4500);
        liveStopObs.fromFreshLiveRead = true;

        const auto runDbVariant = [&](const FakeDbCheckInput& dbIn, const char* reason) {
            BaseFixture fx;
            P03SequenceRehearsalRunner r(makeTargetConfig());
            std::string e;
            const bool prepared = r.prepareAttempt(
                fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                "att-stop-1", tMs(3500), tMs(4000), e);
            const bool stopped = prepared && r.claimAndDispatchStop("att-stop-1", fx.stopPlan.id, fx.stopPlan.revision,
                                   fx.stopApproval.id, FakeStoreOutcome::ConfirmedCommit,
                                   11, tMs(4250), liveStopObs, tMs(5000), e);
            const bool dbOk = stopped && r.recordConfirmedStopAndCheckDb(
                "att-stop-1", true, exitedObs, dbIn, tMs(6250), e);
            const bool expectedDbDenial = !dbOk && e == reason;
            LiveObservationState validStartObs{exitedObs, true};
            validStartObs.observation.observedAt = tMs(8500);
            const bool startOk = r.prepareAndRunStartAfterDbCheck(
                fx.makeValidStartPlan(), fx.makeValidStartApproval(),
                "att-start-1", tMs(8000), FakeStoreOutcome::ConfirmedCommit,
                true, 12, tMs(8250), validStartObs, tMs(8750), e);
            return stopped && expectedDbDenial && !startOk && !r.dbVerifiedForStart() &&
                   e == "Start is forbidden without verified DB check and NeedsReview incident state." &&
                   r.incidentStatus() == p3::IncidentStatus::NeedsReview &&
                   r.startExecutions() == 0;
        };

        FakeDbCheckInput vFailed{};
        vFailed.kind = DbCheckKind::Failed;
        vFailed.checkedAt = tMs(6000);
        check("P03-07a: DB Failed stays NeedsReview with zero start executions", runDbVariant(vFailed, "Database check Failed."));

        FakeDbCheckInput vInconclusive{};
        vInconclusive.kind = DbCheckKind::Inconclusive;
        vInconclusive.checkedAt = tMs(6000);
        check("P03-07b: DB Inconclusive stays NeedsReview with zero start executions", runDbVariant(vInconclusive, "Database check Inconclusive."));

        FakeDbCheckInput vNotRun{};
        vNotRun.kind = DbCheckKind::NotRun;
        vNotRun.checkedAt = tMs(6000);
        check("P03-07c: DB NotRun stays NeedsReview with zero start executions", runDbVariant(vNotRun, "Database check NotRun."));

        FakeDbCheckInput vWritersActive{};
        vWritersActive.kind = DbCheckKind::Passed;
        vWritersActive.writersConfirmedStopped = false;
        vWritersActive.checkedAt = tMs(6000);
        check("P03-07d: unconfirmed writers stay NeedsReview with zero start executions", runDbVariant(vWritersActive, "Writers not confirmed stopped."));

        FakeDbCheckInput vKeyMismatch{};
        vKeyMismatch.kind = DbCheckKind::Passed;
        vKeyMismatch.checkedDatabaseKey = "db-other";
        vKeyMismatch.checkedAt = tMs(6000);
        check("P03-07e: DB key mismatch stays NeedsReview with zero start executions", runDbVariant(vKeyMismatch, "Database key mismatch."));

        FakeDbCheckInput vGenMismatch{};
        vGenMismatch.kind = DbCheckKind::Passed;
        vGenMismatch.checkedIdentity.generation = 99;
        vGenMismatch.checkedAt = tMs(6000);
        check("P03-07f: checkedGeneration mismatch stays NeedsReview with zero start executions", runDbVariant(vGenMismatch, "DB check process identity mismatch."));

        FakeDbCheckInput valid{};
        valid.checkedAt = tMs(6000);
        auto wrongSession = valid;
        wrongSession.checkedIdentity.controllerSessionId = "other-session";
        check("P03-07g: same generation but wrong session prevents start",
              runDbVariant(wrongSession, "DB check process identity mismatch."));
        auto wrongToken = valid;
        wrongToken.checkedIdentity.creationToken = "other-token";
        check("P03-07h: same generation but wrong creation token prevents start",
              runDbVariant(wrongToken, "DB check process identity mismatch."));
        auto wrongPid = valid;
        wrongPid.checkedIdentity.processId = 5102;
        check("P03-07i: same generation but wrong PID prevents start",
              runDbVariant(wrongPid, "DB check process identity mismatch."));
        auto tooEarly = valid;
        tooEarly.checkedAt = tMs(5499);
        check("P03-07j: audit predating the confirmed exit prevents start",
              runDbVariant(tooEarly, "DB check timestamp outside the confirmed-stop interval."));
        auto tooLate = valid;
        tooLate.checkedAt = tMs(6251);
        check("P03-07k: future audit prevents start",
              runDbVariant(tooLate, "DB check timestamp outside the confirmed-stop interval."));
    }

    // P03-08: DB check passes, but missing start approval, reusing stop approval, or unconfirmed start claim
    {
        BaseFixture fx;
        P03SequenceRehearsalRunner runner(makeTargetConfig());
        std::string err;
        runner.prepareAttempt(fx.stopPlan, fx.stopApproval, fx.stopIncident, fx.runningObs,
                              "att-stop-1", tMs(3500), tMs(4000), err);

        LiveObservationState liveStopObs{};
        liveStopObs.observation = fx.runningObs;
        liveStopObs.observation.observedAt = tMs(4500);
        liveStopObs.fromFreshLiveRead = true;
        runner.claimAndDispatchStop("att-stop-1", fx.stopPlan.id, fx.stopPlan.revision,
                                    fx.stopApproval.id, FakeStoreOutcome::ConfirmedCommit,
                                    11, tMs(4250), liveStopObs, tMs(5000), err);

        p3::ProcessObservation exitedObs{};
        exitedObs.identity = fx.target;
        exitedObs.state = p3::ProcessState::Exited;
        exitedObs.controllerRequestedStop = true;
        exitedObs.observedAt = tMs(5500);

        FakeDbCheckInput dbOk{};
        dbOk.kind = DbCheckKind::Passed;
        dbOk.checkedAt = tMs(6000);
        runner.recordConfirmedStopAndCheckDb("att-stop-1", true, exitedObs, dbOk, tMs(6250), err);

        LiveObservationState liveStartObs{};
        liveStartObs.observation = exitedObs;
        liveStartObs.observation.observedAt = tMs(8500);
        liveStartObs.fromFreshLiveRead = true;

        p3::Approval reusedApproval = fx.makeValidStartApproval();
        reusedApproval.id = fx.stopApproval.id;
        const bool reusedOk = runner.prepareAndRunStartAfterDbCheck(
            fx.makeValidStartPlan(), reusedApproval, "att-start-1", tMs(8000),
            FakeStoreOutcome::ConfirmedCommit, true, 12, tMs(8250), liveStartObs, tMs(8750), err);

        p3::Approval rejectedStart = fx.makeValidStartApproval();
        rejectedStart.decision = p3::ApprovalDecision::Reject;
        const bool rejectedStartOk = runner.prepareAndRunStartAfterDbCheck(
            fx.makeValidStartPlan(), rejectedStart, "att-start-2", tMs(8000),
            FakeStoreOutcome::ConfirmedCommit, true, 12, tMs(8250), liveStartObs, tMs(8750), err);

        const bool unconfirmedStartOk = runner.prepareAndRunStartAfterDbCheck(
            fx.makeValidStartPlan(), fx.makeValidStartApproval(), "att-start-3", tMs(8000),
            FakeStoreOutcome::ConfirmedCommit, false, 12, tMs(8250), liveStartObs, tMs(8750), err);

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
