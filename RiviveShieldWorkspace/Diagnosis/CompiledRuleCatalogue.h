#pragma once

#include "../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp"

namespace rivive::rs25 {

// The caller provides the current owned generation and the reviewed window.
// HTTP ownership is independently confirmed by the caller, not by the snapshot alone.
struct Input {
    const p3_draft::Incident& incident;
    const p3_draft::ProcessIdentity& owned;
    std::uint16_t loopbackPort;
    std::string configuredDatabaseKey;
    p3_draft::UtcTime windowStart;
    p3_draft::UtcTime now;
    const std::vector<p3_draft::EvidenceId>& independentlyAttributedHttp;
    bool observationLimitExceeded;
    std::size_t repeatedErrorThreshold;
};

struct Decision {
    p3_draft::RuleAudit audit;
    std::optional<p3_draft::ActionId> proposedAction;
};

// This function does not dispatch, persist plans, modify incident state, or authorize restart.
Decision evaluate(const Input& input);

} // namespace rivive::rs25
