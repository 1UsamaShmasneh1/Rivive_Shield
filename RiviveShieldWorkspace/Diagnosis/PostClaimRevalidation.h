#pragma once

#include "../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp"

#include <optional>
#include <string>
#include <vector>

namespace rivive::rs25 {

// Read-only post-claim revalidation boundary for RS-25.
// Inspects an already-persisted post-claim snapshot, a confirmed dispatch receipt
// for the active execution cycle, and a fresh live process observation before
// any action is invoked. Never mutates state, performs I/O, or invokes OS/network actions.

struct PostClaimRecordSnapshot {
    p3_draft::Incident incident;
    p3_draft::Version recordVersion{0};
    // Optional pre-claim incident revision explicitly passed by caller context if needed;
    // never guessed by subtracting from a post-transition revision.
    std::optional<p3_draft::Version> preClaimIncidentRevision;
    std::vector<p3_draft::RepairAttempt> attempts;
    // Caller must explicitly attest that the record snapshot reflects a durable
    // post-commit read rather than an uncommitted or post-restart history replay alone.
    bool durablePostCommitRead{false};
};

struct VerifiedDispatchReceipt {
    p3_draft::DispatchReceipt receipt;
    // Caller must explicitly attest that the receipt was confirmed in the current
    // execution cycle rather than reconstructed/replayed after a restart.
    bool confirmedInCurrentCycle{false};
};

struct FreshProcessObservation {
    p3_draft::ProcessObservation observation;
    // Caller must explicitly attest that the observation came from a fresh live
    // ownership read rather than a historical/cached snapshot.
    bool fromFreshLiveRead{false};
};

struct PostClaimRevalidationInput {
    PostClaimRecordSnapshot record;
    p3_draft::AttemptId attemptId;
    p3_draft::PlanId planId;
    p3_draft::Version planRevision{0};
    p3_draft::ApprovalId approvalId;
    VerifiedDispatchReceipt dispatchReceipt;
    FreshProcessObservation liveObservation;
    p3_draft::UtcTime now{};
};

struct PostClaimRevalidationReport {
    bool valid{false};
    std::optional<p3_draft::Error> error;
    std::optional<p3_draft::ActionId> validatedAction;
    std::optional<p3_draft::ProcessIdentity> validatedTarget;
};

PostClaimRevalidationReport revalidateAfterConfirmedClaim(
    const PostClaimRevalidationInput& input);

} // namespace rivive::rs25
