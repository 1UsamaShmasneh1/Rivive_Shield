#include "PostClaimRevalidation.h"

#include <limits>

namespace rivive::rs25 {
namespace {

PostClaimRevalidationReport reject(p3_draft::ErrorCode code, std::string message) {
    return PostClaimRevalidationReport{
        false,
        p3_draft::Error{code, std::move(message)},
        std::nullopt,
        std::nullopt
    };
}

bool hasCompleteIdentity(const p3_draft::ProcessIdentity& id) {
    return !id.controllerSessionId.empty() &&
           id.generation != 0 &&
           id.processId != 0 &&
           !id.creationToken.empty();
}

bool sameIdentity(const p3_draft::ProcessIdentity& a, const p3_draft::ProcessIdentity& b) {
    return a.controllerSessionId == b.controllerSessionId &&
           a.generation == b.generation &&
           a.processId == b.processId &&
           a.creationToken == b.creationToken;
}

bool isSupportedAction(p3_draft::ActionId action) {
    return action == p3_draft::ActionId::ForceStopOwnedTarget ||
           action == p3_draft::ActionId::StartStoppedOwnedTarget;
}

} // namespace

PostClaimRevalidationReport revalidateAfterConfirmedClaim(
    const PostClaimRevalidationInput& input) {
    // 1. Require durable post-commit incident in Executing state and unique Dispatching attempt.
    if (!input.record.durablePostCommitRead || input.record.recordVersion == 0) {
        return reject(
            p3_draft::ErrorCode::Conflict,
            "Post-claim record lacks confirmed post-commit state or valid record version.");
    }
    if (input.record.incident.id.empty() ||
        input.record.incident.status != p3_draft::IncidentStatus::Executing) {
        return reject(
            p3_draft::ErrorCode::Conflict,
            "Post-claim revalidation requires incident in Executing state.");
    }
    if (input.attemptId.empty()) {
        return reject(
            p3_draft::ErrorCode::InvalidArgument,
            "Attempt identifier must not be empty.");
    }

    const p3_draft::RepairAttempt* matchedAttempt = nullptr;
    for (const auto& attempt : input.record.attempts) {
        if (attempt.id != input.attemptId &&
            (attempt.status == p3_draft::AttemptStatus::Dispatching ||
             attempt.status == p3_draft::AttemptStatus::Uncertain)) {
            return reject(p3_draft::ErrorCode::Conflict,
                          "Another dispatch is in progress or its effect is unresolved.");
        }
        if (attempt.id == input.attemptId) {
            if (matchedAttempt != nullptr) {
                return reject(
                    p3_draft::ErrorCode::Conflict,
                    "Duplicate repair attempt identifier found in post-claim record.");
            }
            matchedAttempt = &attempt;
        }
    }
    if (matchedAttempt == nullptr) {
        return reject(
            p3_draft::ErrorCode::NotFound,
            "Referenced repair attempt was not found in post-claim record.");
    }
    if (matchedAttempt->incidentId != input.record.incident.id) {
        return reject(
            p3_draft::ErrorCode::Conflict,
            "Repair attempt incidentId does not match post-claim incident.");
    }
    if (matchedAttempt->status != p3_draft::AttemptStatus::Dispatching) {
        return reject(
            p3_draft::ErrorCode::Conflict,
            "Repair attempt must be in Dispatching state after claim.");
    }
    if (!matchedAttempt->dispatchClaimedAt.has_value()) {
        return reject(
            p3_draft::ErrorCode::Conflict,
            "Repair attempt is missing dispatchClaimedAt timestamp.");
    }

    // 2. Match confirmed dispatch receipt against incident, attempt, recordVersion, and claim time.
    const auto& receipt = input.dispatchReceipt.receipt;
    if (!input.dispatchReceipt.confirmedInCurrentCycle) {
        return reject(
            p3_draft::ErrorCode::Conflict,
            "Dispatch receipt is not confirmed in the current execution cycle.");
    }
    if (receipt.incidentId.empty() || receipt.attemptId.empty() || receipt.recordVersion == 0) {
        return reject(
            p3_draft::ErrorCode::InvalidArgument,
            "Dispatch receipt contains empty identifiers or zero recordVersion.");
    }
    if (receipt.incidentId != input.record.incident.id ||
        receipt.attemptId != matchedAttempt->id ||
        receipt.recordVersion != input.record.recordVersion ||
        receipt.claimedAt != *matchedAttempt->dispatchClaimedAt) {
        return reject(
            p3_draft::ErrorCode::Conflict,
            "Dispatch receipt does not match incident, attempt, recordVersion, or claim timestamp.");
    }

    // 3. Link attempt to unique stored plan and unique explicit Approve decision on the same incident.
    if (input.planId.empty() || input.planRevision == 0 || input.approvalId.empty()) {
        return reject(
            p3_draft::ErrorCode::InvalidArgument,
            "Plan identifier, plan revision, and approval identifier must be present.");
    }
    if (matchedAttempt->planId != input.planId ||
        matchedAttempt->planRevision != input.planRevision ||
        matchedAttempt->approvalId != input.approvalId) {
        return reject(
            p3_draft::ErrorCode::Conflict,
            "Repair attempt plan/approval linkage does not match requested values.");
    }

    const p3_draft::RepairPlan* matchedPlan = nullptr;
    for (const auto& plan : input.record.incident.plans) {
        if (plan.id == input.planId && plan.revision == input.planRevision) {
            if (matchedPlan != nullptr) {
                return reject(
                    p3_draft::ErrorCode::Conflict,
                    "Duplicate plan identifier and revision found on the incident.");
            }
            matchedPlan = &plan;
        }
    }
    if (matchedPlan == nullptr) {
        return reject(
            p3_draft::ErrorCode::NotFound,
            "Referenced plan and revision were not found on the incident.");
    }
    if (matchedPlan->incidentId != input.record.incident.id) {
        return reject(
            p3_draft::ErrorCode::Conflict,
            "Plan incidentId does not match post-claim incident.");
    }
    if (!isSupportedAction(matchedPlan->action)) {
        return reject(
            p3_draft::ErrorCode::InvalidArgument,
            "Plan action is outside supported P3 actions.");
    }
    if (!hasCompleteIdentity(matchedPlan->expectedProcess)) {
        return reject(
            p3_draft::ErrorCode::NotOwner,
            "Plan expectedProcess identity is incomplete.");
    }

    const p3_draft::Approval* matchedApproval = nullptr;
    for (const auto& approval : input.record.incident.approvals) {
        if (approval.id == input.approvalId) {
            if (matchedApproval != nullptr) {
                return reject(
                    p3_draft::ErrorCode::Conflict,
                    "Duplicate approval identifier found on the incident.");
            }
            matchedApproval = &approval;
        }
    }
    if (matchedApproval == nullptr) {
        return reject(
            p3_draft::ErrorCode::ApprovalRequired,
            "Referenced approval was not found on the incident.");
    }
    if (matchedApproval->incidentId != input.record.incident.id ||
        matchedApproval->planId != matchedPlan->id ||
        matchedApproval->planRevision != matchedPlan->revision ||
        matchedApproval->decision != p3_draft::ApprovalDecision::Approve) {
        return reject(
            p3_draft::ErrorCode::ApprovalRequired,
            "Approval is missing, not approved, or mismatched with plan/incident.");
    }
    // A successful claim advances the incident revision exactly once. The
    // independent record version can also advance for record-only writes.
    const auto approvedRevision = matchedApproval->incidentRevision;
    if (approvedRevision == 0 || approvedRevision == std::numeric_limits<p3_draft::Version>::max() ||
        input.record.incident.revision != approvedRevision + 1 ||
        (input.record.preClaimIncidentRevision &&
         approvedRevision != *input.record.preClaimIncidentRevision)) {
        return reject(
            p3_draft::ErrorCode::ApprovalRequired,
            "Approval and committed incident revisions do not identify the same claim.");
    }

    // 4. Timeline checks: plan created <= approval decided <= attempt prepared <= dispatch claimed <= now,
    //    plan not expired (now < expiresAt), and fresh observation within [claimedAt, now].
    const p3_draft::UtcTime claimedAt = *matchedAttempt->dispatchClaimedAt;
    if (input.now >= matchedPlan->expiresAt) {
        return reject(
            p3_draft::ErrorCode::Stale,
            "Plan has expired or evaluation time equals expiration time.");
    }
    if (matchedAttempt->preparedAt < matchedPlan->createdAt) {
        return reject(
            p3_draft::ErrorCode::InvalidArgument,
            "Attempt preparation timestamp precedes plan creation.");
    }
    if (claimedAt < matchedAttempt->preparedAt || claimedAt > input.now) {
        return reject(
            p3_draft::ErrorCode::InvalidArgument,
            "Dispatch claim timestamp is before attempt preparation or in the future.");
    }
    if (matchedApproval->decidedAt < matchedPlan->createdAt ||
        matchedApproval->decidedAt > matchedAttempt->preparedAt ||
        matchedApproval->decidedAt > claimedAt ||
        matchedApproval->decidedAt > input.now) {
        return reject(
            p3_draft::ErrorCode::ApprovalRequired,
            "Approval timestamp violates plan creation <= approval <= attempt preparation <= dispatch claim.");
    }

    // 5. Fresh live observation and complete process identity + state matching action.
    const auto& obs = input.liveObservation.observation;
    if (!input.liveObservation.fromFreshLiveRead) {
        return reject(
            p3_draft::ErrorCode::Stale,
            "Process observation is not attested as a fresh live ownership read.");
    }
    if (obs.observedAt > input.now || obs.observedAt < claimedAt) {
        return reject(
            p3_draft::ErrorCode::Stale,
            "Live process observation timestamp is in the future or older than dispatch claim.");
    }
    if (!hasCompleteIdentity(obs.identity)) {
        return reject(
            p3_draft::ErrorCode::NotOwner,
            "Live process observation has an incomplete process identity.");
    }
    if (!sameIdentity(obs.identity, matchedPlan->expectedProcess)) {
        return reject(
            p3_draft::ErrorCode::NotOwner,
            "Live process identity does not match plan expectedProcess.");
    }

    const p3_draft::ProcessState requiredState =
        (matchedPlan->action == p3_draft::ActionId::ForceStopOwnedTarget)
            ? p3_draft::ProcessState::Running
            : p3_draft::ProcessState::Exited;
    if (obs.state != requiredState) {
        return reject(
            p3_draft::ErrorCode::Conflict,
            "Live process state does not satisfy required state for plan action.");
    }

    return PostClaimRevalidationReport{
        true,
        std::nullopt,
        matchedPlan->action,
        matchedPlan->expectedProcess
    };
}

} // namespace rivive::rs25
