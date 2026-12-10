#include "../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp"
#include <utility>

namespace rivive::p3_draft {

PlanPolicy::PlanPolicy(TargetConfiguration configuration)
    : configuration_(std::move(configuration)) {}

namespace {
// Proposal and pre-claim checks share metadata, not lifecycle rules.
Status validateMetadata(const RepairPlan& plan, const Incident& incident,
                        const TargetConfiguration& configuration, UtcTime now) {
    if (plan.id.empty() || plan.incidentId != incident.id || plan.revision == 0 ||
        plan.createdAt > now || plan.expiresAt <= now) {
        return Error{ErrorCode::InvalidArgument, "Plan metadata or expiry is invalid."};
    }
    if (plan.expectedProcess.controllerSessionId.empty() ||
        plan.expectedProcess.generation == 0 ||
        plan.expectedProcess.processId == 0 ||
        plan.expectedProcess.creationToken.empty()) {
        return Error{ErrorCode::NotOwner, "Plan lacks verified owned process identity."};
    }
    if (configuration.executablePath.empty() || configuration.loopbackPort == 0) {
        return Error{ErrorCode::InvalidArgument, "Target configuration is invalid."};
    }

    if (plan.action != ActionId::StartStoppedOwnedTarget &&
        plan.action != ActionId::ForceStopOwnedTarget) {
        return Error{ErrorCode::Unsupported, "Action is not on the allowlist."};
    }
    return std::monostate{};
}
} // namespace

Status PlanPolicy::validate(const RepairPlan& plan, const Incident& incident, UtcTime now) const {
    const auto base = validateMetadata(plan, incident, configuration_, now);
    if (std::holds_alternative<Error>(base)) return base;
    if (plan.action == ActionId::StartStoppedOwnedTarget) {
        if (incident.status != IncidentStatus::Diagnosing && incident.status != IncidentStatus::NeedsReview) {
            return Error{ErrorCode::Conflict, "Start plan invalid outside Diagnosing or NeedsReview status."};
        }
    } else if (plan.action == ActionId::ForceStopOwnedTarget) {
        if (incident.status != IncidentStatus::Diagnosing) {
            return Error{ErrorCode::Conflict, "Force-stop plan invalid outside Diagnosing status."};
        }
    }
    return std::monostate{};
}


Status PlanPolicy::revalidate(
    const RepairPlan& plan, const Approval& approval, const Incident& incident,
    const ProcessObservation& current, UtcTime now) const {
    // Read-only pre-claim gate. A successful result is not dispatch authority.
    // The coordinator still needs a confirmed durable claim, then a final
    // authoritative plan/target check before any external call.
    if (incident.status != IncidentStatus::AwaitingApproval) {
        return Error{ErrorCode::Conflict, "Pre-claim revalidation requires AwaitingApproval."};
    }
    const auto base = validateMetadata(plan, incident, configuration_, now);
    if (std::holds_alternative<Error>(base)) return base;
    if (approval.id.empty() || approval.decision != ApprovalDecision::Approve ||
        approval.planId != plan.id || approval.planRevision != plan.revision ||
        approval.incidentId != incident.id || approval.incidentRevision != incident.revision ||
        approval.decidedAt < plan.createdAt || approval.decidedAt > now) {
        return Error{ErrorCode::ApprovalRequired, "Approval does not match the awaiting plan."};
    }
    const auto requiredState = plan.action == ActionId::ForceStopOwnedTarget
        ? ProcessState::Running : ProcessState::Exited;
    if (current.state != requiredState ||
        current.identity.controllerSessionId != plan.expectedProcess.controllerSessionId ||
        current.identity.generation != plan.expectedProcess.generation ||
        current.identity.processId != plan.expectedProcess.processId ||
        current.identity.creationToken != plan.expectedProcess.creationToken) {
        return Error{ErrorCode::Stale, "Current owned process generation or state mismatch."};
    }
    return std::monostate{};
}

} // namespace rivive::p3_draft
