#include "PostClaimRevalidation.h"
#include "PlanPolicyTestProof.h"

#include <chrono>
#include <iostream>
#include <string>

namespace {

namespace p3 = rivive::p3_draft;

p3::UtcTime tMs(long long msFromEpoch) {
    return p3::UtcTime{std::chrono::milliseconds{msFromEpoch}};
}

p3::ProcessIdentity makeTarget(const std::string& session = "sess-1",
                               std::uint64_t gen = 10,
                               std::uint32_t pid = 4242,
                               const std::string& token = "tok-4242") {
    return p3::ProcessIdentity{session, gen, pid, token};
}

// Supply the full P02 proof only at the pre-claim boundary. The independent
// post-claim receipt tests intentionally use a minimal dispatch record.
rivive::rs25::PostClaimRevalidationInput makeValidStopInput() {
    using namespace rivive::rs25;

    const auto target = makeTarget();
    const p3::IncidentId incId = "inc-100";
    const p3::PlanId planId = "plan-stop-1";
    const p3::Version planRev = 1;
    const p3::ApprovalId appId = "appr-stop-1";
    const p3::AttemptId attId = "att-1";
    const p3::Version recVer = 5;

    // Ordering: createdAt (100000) <= decidedAt (105000) <= preparedAt (110000) <= claimedAt (120000)
    p3::RepairPlan plan{};
    plan.id = planId;
    plan.incidentId = incId;
    plan.revision = planRev;
    plan.action = p3::ActionId::ForceStopOwnedTarget;
    plan.expectedProcess = target;
    plan.createdAt = tMs(100000);
    plan.expiresAt = tMs(200000);

    p3::Approval approval{};
    approval.id = appId;
    approval.incidentId = incId;
    approval.planId = planId;
    approval.planRevision = planRev;
    approval.incidentRevision = 2;
    approval.decision = p3::ApprovalDecision::Approve;
    approval.decidedAt = tMs(105000);

    p3::Incident incident{};
    incident.id = incId;
    incident.revision = 3;
    incident.status = p3::IncidentStatus::Executing;
    incident.plans.push_back(plan);
    incident.approvals.push_back(approval);

    p3::RepairAttempt attempt{};
    attempt.id = attId;
    attempt.incidentId = incId;
    attempt.planId = planId;
    attempt.planRevision = planRev;
    attempt.approvalId = appId;
    attempt.status = p3::AttemptStatus::Dispatching;
    attempt.preparedAt = tMs(110000);
    attempt.dispatchClaimedAt = tMs(120000);

    p3::DispatchReceipt receipt{};
    receipt.attemptId = attId;
    receipt.incidentId = incId;
    receipt.recordVersion = recVer;
    receipt.claimedAt = tMs(120000);

    p3::ProcessObservation obs{};
    obs.identity = target;
    obs.state = p3::ProcessState::Running;
    obs.observedAt = tMs(121000);

    PostClaimRevalidationInput input{};
    input.record.incident = incident;
    input.record.recordVersion = recVer;
    input.record.preClaimIncidentRevision = 2;
    input.record.attempts.push_back(attempt);
    input.record.durablePostCommitRead = true;
    input.attemptId = attId;
    input.planId = planId;
    input.planRevision = planRev;
    input.approvalId = appId;
    input.dispatchReceipt.receipt = receipt;
    input.dispatchReceipt.confirmedInCurrentCycle = true;
    input.liveObservation.observation = obs;
    input.liveObservation.fromFreshLiveRead = true;
    input.now = tMs(125000);
    return input;
}

rivive::rs25::PostClaimRevalidationInput makeValidStartInput() {
    auto input = makeValidStopInput();
    input.record.incident.plans[0].id = "plan-start-1";
    input.record.incident.plans[0].action = p3::ActionId::StartStoppedOwnedTarget;
    input.record.incident.approvals[0].id = "appr-start-1";
    input.record.incident.approvals[0].planId = "plan-start-1";
    input.record.attempts[0].planId = "plan-start-1";
    input.record.attempts[0].approvalId = "appr-start-1";
    input.planId = "plan-start-1";
    input.approvalId = "appr-start-1";
    input.liveObservation.observation.state = p3::ProcessState::Exited;
    return input;
}

} // namespace

int main() {
    using namespace rivive::rs25;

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

    // 1. Confirmed claim + valid approval + Executing/Dispatching + Running target for stop
    {
        const auto res = revalidateAfterConfirmedClaim(makeValidStopInput());
        check("stop: valid post-claim revalidation passes",
              res.valid && !res.error.has_value() &&
              res.validatedAction == p3::ActionId::ForceStopOwnedTarget &&
              res.validatedTarget.has_value() &&
              res.validatedTarget->processId == 4242);
    }

    // 2. Same conditions with separate start plan, its approval, and Exited target
    {
        const auto res = revalidateAfterConfirmedClaim(makeValidStartInput());
        check("start: valid post-claim revalidation passes",
              res.valid && !res.error.has_value() &&
              res.validatedAction == p3::ActionId::StartStoppedOwnedTarget &&
              res.validatedTarget.has_value() &&
              res.validatedTarget->generation == 10);
    }

    // Exercise RS-25's read-only gates against every canonical status. The
    // application state machine and the repository transaction are tested separately.
    {
        using S = p3::IncidentStatus;
        const p3::PlanPolicy policy({"demo", "worker.exe", {}, ".", "db", 18090});
        for (const auto state : {S::Detected, S::Diagnosing, S::AwaitingApproval, S::Executing,
                                 S::Verifying, S::Recovered, S::NeedsReview, S::Declined, S::Unresolved}) {
            auto in = makeValidStopInput();
            auto& incident = in.record.incident;
            incident.status = state;
            const auto& plan = incident.plans.front();
            const auto& approval = incident.approvals.front();
            check("only Executing permits post-claim validation",
                  revalidateAfterConfirmedClaim(in).valid == (state == S::Executing));
            auto proposal = plan;
            proposal.createdAt = tMs(122000);
            rs13_test::supplyProof(incident, proposal, 18090);
            auto decision = approval;
            decision.incidentRevision = 5;
            decision.decidedAt = tMs(123000);
            incident.revision = decision.incidentRevision;
            incident.plans = {proposal};
            incident.approvals = {decision};
            auto observed = in.liveObservation.observation;
            observed.observedAt = tMs(124000);
            check("only AwaitingApproval permits pre-claim validation",
                  std::holds_alternative<std::monostate>(policy.revalidate(
                      proposal, decision, incident, observed, in.now)) ==
                      (state == S::AwaitingApproval));
            --incident.revision;
            incident.plans.clear();
            incident.approvals.clear();
            check("only Diagnosing permits a stop proposal",
                  std::holds_alternative<std::monostate>(policy.validate(proposal, incident, in.now)) ==
                      (state == S::Diagnosing));
        }
    }
    // 3. Unconfirmed receipt / restart replay / missing receipt
    {
        auto in = makeValidStopInput();
        in.dispatchReceipt.confirmedInCurrentCycle = false;
        const auto res = revalidateAfterConfirmedClaim(in);
        check("receipt: unconfirmed or restart-replayed receipt is rejected", !res.valid);
    }

    // 4. Receipt id, recordVersion, or claimedAt mismatch
    {
        auto in = makeValidStopInput();
        in.dispatchReceipt.receipt.recordVersion = 99;
        const auto res = revalidateAfterConfirmedClaim(in);
        check("receipt: mismatched recordVersion is rejected", !res.valid);
    }

    // 5. Wrong/duplicate attempt or non-Executing / non-Dispatching state
    {
        auto in = makeValidStopInput();
        in.record.attempts[0].status = p3::AttemptStatus::Prepared;
        const auto res = revalidateAfterConfirmedClaim(in);
        check("attempt: Prepared attempt is rejected", !res.valid);
    }

    // 6. Denied/missing approval, mismatched planRevision, or cross-action approval
    {
        auto in = makeValidStopInput();
        in.record.incident.approvals[0].decision = p3::ApprovalDecision::Reject;
        const auto res = revalidateAfterConfirmedClaim(in);
        check("approval: non-Approve decision is rejected", !res.valid);
    }

    // 7. Approval decided after attempt preparation (even before now) is rejected
    {
        auto in = makeValidStopInput();
        in.record.incident.approvals[0].decidedAt = tMs(115000);
        in.now = tMs(125000);
        const auto res = revalidateAfterConfirmedClaim(in);
        check("timing: approval after attempt preparation (before now) is rejected", !res.valid);
    }

    // 8. Approval decided after dispatch claim (even before now) is rejected
    {
        auto in = makeValidStopInput();
        in.record.attempts[0].preparedAt = tMs(106000);
        in.record.incident.approvals[0].decidedAt = tMs(122000);
        in.now = tMs(125000);
        const auto res = revalidateAfterConfirmedClaim(in);
        check("timing: approval after dispatch claim (before now) is rejected", !res.valid);
    }

    // 9. Duplicate plan with same (planId, planRevision) is rejected
    {
        auto in = makeValidStopInput();
        in.record.incident.plans.push_back(in.record.incident.plans[0]);
        const auto res = revalidateAfterConfirmedClaim(in);
        check("duplicate: duplicate (planId, planRevision) is rejected", !res.valid);
    }

    // 10. Duplicate approval with same approvalId is rejected
    {
        auto in = makeValidStopInput();
        in.record.incident.approvals.push_back(in.record.incident.approvals[0]);
        const auto res = revalidateAfterConfirmedClaim(in);
        check("duplicate: duplicate approvalId is rejected", !res.valid);
    }

    // 11. now == expiresAt, claim before preparedAt or in future, or stale/future observation
    {
        auto in = makeValidStopInput();
        in.now = in.record.incident.plans[0].expiresAt;
        const auto res = revalidateAfterConfirmedClaim(in);
        check("timing: now == expiresAt is rejected", !res.valid);
    }

    // 12. Mismatched session/generation/PID/token, incomplete identity, wrong target state, or non-fresh observation
    {
        auto in = makeValidStopInput();
        in.liveObservation.observation.identity.generation = 999;
        const auto res = revalidateAfterConfirmedClaim(in);
        check("identity: generation mismatch is rejected", !res.valid);
    }

    // 13. Original pre-claim AwaitingApproval path on PlanPolicy remains intact
    {
        p3::RepairPlan plan{};
        plan.id = "p-pre-1";
        plan.incidentId = "inc-pre-1";
        plan.revision = 1;
        plan.action = p3::ActionId::ForceStopOwnedTarget;
        plan.expectedProcess = makeTarget();
        plan.createdAt = tMs(21000);
        plan.expiresAt = tMs(50000);

        p3::Approval approval{};
        approval.id = "a-pre-1";
        approval.incidentId = "inc-pre-1";
        approval.planId = "p-pre-1";
        approval.planRevision = 1;
        approval.incidentRevision = 5;
        approval.decision = p3::ApprovalDecision::Approve;
        approval.decidedAt = tMs(22000);

        p3::Incident inc{};
        inc.id = "inc-pre-1";
        inc.revision = 5;
        rs13_test::supplyProof(inc, plan, 8080);
        inc.status = p3::IncidentStatus::AwaitingApproval;
        inc.plans.push_back(plan);
        inc.approvals.push_back(approval);

        p3::ProcessObservation obs{};
        obs.identity = makeTarget();
        obs.state = p3::ProcessState::Running;
        obs.observedAt = tMs(24000);

        p3::TargetConfiguration cfg{};
        cfg.executablePath = "C:\\RiviveShield\\owned-target.exe";
        cfg.loopbackPort = 8080;
        p3::PlanPolicy policy(cfg);
        const auto status = policy.revalidate(plan, approval, inc, obs, tMs(25000));
        check("pre-claim: PlanPolicy::revalidate under AwaitingApproval succeeds",
              std::holds_alternative<std::monostate>(status));
    }

    for (const auto status : {p3::AttemptStatus::Dispatching, p3::AttemptStatus::Uncertain,
                              p3::AttemptStatus::Succeeded, p3::AttemptStatus::Failed}) {
        auto input = makeValidStartInput();
        auto other = input.record.attempts.front();
        other.id = "previous-stop";
        other.planId = "previous-plan";
        other.approvalId = "previous-approval";
        other.status = status;
        input.record.attempts.insert(input.record.attempts.begin(), other);
        const auto result = revalidateAfterConfirmedClaim(input);
        if (status == p3::AttemptStatus::Dispatching || status == p3::AttemptStatus::Uncertain) {
            check(status == p3::AttemptStatus::Dispatching ? "second dispatch in progress" : "uncertain prior dispatch",
                  !result.valid && result.error && result.error->code == p3::ErrorCode::Conflict &&
                  !result.validatedAction && !result.validatedTarget);
        } else {
            check("settled history does not block a fresh claim", result.valid);
        }
    }
    {
        auto input = makeValidStopInput();
        input.record.incident.revision = *input.record.preClaimIncidentRevision;
        check("claim must advance incident revision", !revalidateAfterConfirmedClaim(input).valid);
        input = makeValidStopInput();
        input.record.preClaimIncidentRevision.reset();
        input.record.incident.approvals.front().incidentRevision = 0;
        check("missing prior revision cannot mask an invalid approval", !revalidateAfterConfirmedClaim(input).valid);
    }

    if (failed != 0) {
        std::cerr << "Failed checks: " << failed << "\n";
        return 1;
    }
    std::cout << "Passed post-claim revalidation checks: " << passed << "\n";
    return 0;
}
