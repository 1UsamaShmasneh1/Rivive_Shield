#include "DiagnosisProposal.h"
#include <algorithm>
#include <utility>

namespace rivive::rs25 {
using namespace p3_draft;

Result<DiagnosisResult> buildProposal(const Input& in, const PlanId& id, Version revision,
                                      UtcTime expires, const ValidatePlan& validate) {
    if (in.incident.id.empty() || in.incident.status != IncidentStatus::Diagnosing)
        return Error{ErrorCode::InvalidArgument, "An active diagnosis is required."};
    auto decision = evaluate(in);
    DiagnosisResult out{in.incident.kind, std::nullopt, std::move(decision.audit), {}};
    if (!decision.proposedAction) {
        out.explanation = out.audit.matchedRuleId == "RS25-R3"
            ? "Database check failed; inspect the evidence. No repair is proposed."
            : "Insufficient supported evidence for a repair proposal.";
        return out;
    }
    if (id.empty() || revision == 0 || expires <= in.now || !validate)
        return Error{ErrorCode::InvalidArgument, "Proposal identity, expiry or policy is invalid."};
    if (std::any_of(in.incident.plans.begin(), in.incident.plans.end(),
                    [&](const RepairPlan& plan) { return plan.id == id; }))
        return Error{ErrorCode::Conflict, "Proposal identity already exists."};

    out.explanation = *decision.proposedAction == ActionId::StartStoppedOwnedTarget
        ? "The owned target exited. A bounded start is proposed for operator review."
        : "Repeated HTTP server errors were observed on the owned generation. Stop is proposed for operator review.";
    RepairPlan plan{id, in.incident.id, revision, *decision.proposedAction, in.owned,
                    out.audit.evidenceRefs, in.now, expires, out.explanation};
    auto policyResult = validate(plan, in.incident, in.now);
    if (const auto* failure = std::get_if<Error>(&policyResult))
        return *failure;
    out.proposedPlan = std::move(plan);
    return out;
}

} // namespace rivive::rs25
