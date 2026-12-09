#include "../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp"
#include <utility>

namespace rivive::p3_draft {

PlanPolicy::PlanPolicy(TargetConfiguration configuration)
    : configuration_(std::move(configuration)) {}

Status PlanPolicy::validate(const RepairPlan& plan, const Incident& incident, UtcTime now) const {
    if (plan.id.empty() || plan.incidentId != incident.id || plan.revision == 0 || plan.expiresAt <= now) {
        return Error{ErrorCode::InvalidArgument, "Plan metadata or expiry is invalid."};
    }
    if (plan.expectedProcess.controllerSessionId.empty() ||
        plan.expectedProcess.generation == 0 ||
        plan.expectedProcess.processId == 0 ||
        plan.expectedProcess.creationToken.empty()) {
        return Error{ErrorCode::NotOwner, "Plan lacks verified owned process identity."};
    }
    if (configuration_.executablePath.empty() || configuration_.loopbackPort == 0) {
        return Error{ErrorCode::InvalidArgument, "Target configuration is invalid."};
    }
    if (plan.action == ActionId::StartStoppedOwnedTarget) {
        if (incident.status != IncidentStatus::Diagnosing && incident.status != IncidentStatus::NeedsReview) {
            return Error{ErrorCode::Conflict, "Start plan invalid outside Diagnosing or NeedsReview status."};
        }
    } else if (plan.action == ActionId::ForceStopOwnedTarget) {
        if (incident.status != IncidentStatus::Diagnosing) {
            return Error{ErrorCode::Conflict, "Force-stop plan invalid outside Diagnosing status."};
        }
    } else {
        return Error{ErrorCode::Unsupported, "Action is not on the allowlist."};
    }
    return std::monostate{};
}

Status PlanPolicy::revalidate(
    const RepairPlan& plan, const Approval& approval, const Incident& incident,
    const ProcessObservation& current, UtcTime now) const {
    auto base = validate(plan, incident, now);
    if (std::holds_alternative<Error>(base)) return base;
    if (approval.decision != ApprovalDecision::Approve ||
        approval.planId != plan.id || approval.planRevision != plan.revision ||
        approval.incidentRevision != incident.revision) {
        return Error{ErrorCode::ApprovalRequired, "Approval mismatch or expired."};
    }
    if (current.state == ProcessState::Unknown ||
        current.identity.controllerSessionId != plan.expectedProcess.controllerSessionId ||
        current.identity.generation != plan.expectedProcess.generation ||
        current.identity.processId != plan.expectedProcess.processId ||
        current.identity.creationToken != plan.expectedProcess.creationToken) {
        return Error{ErrorCode::Stale, "Current owned process generation mismatch."};
    }
    return std::monostate{};
}

} // namespace rivive::p3_draft
