#pragma once
#include "CompiledRuleCatalogue.h"

namespace rivive::rs25 {

// Internal bridge. The application must supply independently verified ownership/window facts
// and an authoritative PlanPolicy validator. The bridge never creates approval or dispatches.
using ValidatePlan = std::function<p3_draft::Status(
    const p3_draft::RepairPlan&, const p3_draft::Incident&, p3_draft::UtcTime)>;

p3_draft::Result<p3_draft::DiagnosisResult> buildProposal(
    const Input& input, const p3_draft::PlanId& id, p3_draft::Version revision,
    p3_draft::UtcTime expires, const ValidatePlan& validate);

} // namespace rivive::rs25
