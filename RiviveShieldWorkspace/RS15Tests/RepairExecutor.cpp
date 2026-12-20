// Isolated stop-only extraction of the executor in the local RS-18 rehearsal
// (82a84bf, IncidentRuntime/Recovery.cpp). Link only into rs15_dispatch_checks.
// No startup, SQLite, coordinator, verification or desktop composition here.
#include "p3_draft.hpp"
#include "PostClaimRevalidation.h"

#include <algorithm>
#include <limits>
#include <unordered_set>

namespace rivive::p3_draft {

    RepairExecutor::RepairExecutor(OwnedDemoProcess& target, IncidentRepository& repository,
        const PlanPolicy& policy, Now now)
        : target_(target), repository_(repository), policy_(policy), now_(std::move(now)) {
    }

    Result<ExecutionResult> RepairExecutor::executeOnce(
        const PlanId& planId, const ApprovalId& approvalId, const AttemptId& attemptId,
        const IncidentId& incidentId, Deadline deadline) {
        std::unique_lock<std::mutex> lock(executionMutex_, std::try_to_lock);
        if (!lock) return Error{ ErrorCode::Busy, "Execution already in progress." };
        const auto expired = [&] { return SteadyTime::clock::now() >= deadline; };
        if (expired()) return Error{ ErrorCode::Expired, "Execution deadline elapsed." };
        if (planId.empty() || approvalId.empty() || attemptId.empty() || incidentId.empty())
            return Error{ ErrorCode::InvalidArgument, "Missing execution identity." };

        const auto loaded = repository_.load(incidentId);
        if (const auto* error = std::get_if<Error>(&loaded)) return *error;
        const auto& before = std::get<IncidentRecord>(loaded);
        const auto& incident = before.incident;
        const Error blocked{ ErrorCode::Conflict, "No unique active approved Prepared attempt." };
        constexpr auto maximum = (std::numeric_limits<Version>::max)();
        if (!before.recordVersion || before.recordVersion == maximum || !incident.revision ||
            incident.revision == maximum || incident.id != incidentId ||
            incident.status != IncidentStatus::AwaitingApproval || incident.plans.empty() ||
            incident.approvals.empty() || before.attempts.empty()) return blocked;

        const auto& plan = incident.plans.back();
        const auto& approval = incident.approvals.back();
        const auto& attempt = before.attempts.back();
        if (plan.action != ActionId::ForceStopOwnedTarget)
            return Error{ ErrorCode::Unsupported, "Start is disabled in the isolated checks." };
        if (plan.id != planId || approval.id != approvalId || attempt.id != attemptId ||
            attempt.incidentId != incidentId || attempt.planId != planId ||
            attempt.planRevision != plan.revision || attempt.approvalId != approvalId ||
            attempt.status != AttemptStatus::Prepared || attempt.dispatchClaimedAt ||
            attempt.preparedAt < approval.decidedAt) return blocked;

        const auto eligible = [&](const IncidentRecord& record) {
            const auto& i = record.incident;
            return std::count_if(i.plans.begin(), i.plans.end(), [&](const auto& p) {
                return p.id == planId && p.revision == plan.revision;
                }) == 1 &&
                std::count_if(i.approvals.begin(), i.approvals.end(), [&](const auto& a) {
                    return a.id == approvalId;
                    }) == 1 &&
                    std::count_if(record.attempts.begin(), record.attempts.end(), [&](const auto& a) {
                        return a.id == attemptId || a.approvalId == approvalId ||
                            (a.planId == planId && a.planRevision == plan.revision) ||
                            a.status == AttemptStatus::Dispatching || a.status == AttemptStatus::Uncertain;
                        }) == 1 &&
                        std::none_of(record.preparedTerminations.begin(), record.preparedTerminations.end(),
                            [&](const auto& t) { return t.attemptId == attemptId; }) &&
                            std::none_of(record.executions.begin(), record.executions.end(),
                                [&](const auto& e) { return e.attemptId == attemptId; });
            };
        if (!eligible(before)) return blocked;

        const auto preflight = target_.observe();
        if (const auto* error = std::get_if<Error>(&preflight)) return *error;
        const auto& current = std::get<ProcessObservation>(preflight);
        const auto claimTime = now_();
        if (current.controllerRequestedStop || current.exitCode || current.observedAt > claimTime ||
            current.observedAt < attempt.preparedAt || attempt.preparedAt > claimTime) return blocked;
        const auto gate = policy_.revalidate(plan, approval, incident, current, claimTime);
        if (const auto* error = std::get_if<Error>(&gate)) return *error;
        if (expired()) return Error{ ErrorCode::Expired, "Expired before claim." };

        const auto claimed = repository_.claimDispatch(incidentId, attemptId, before.recordVersion, claimTime);
        if (const auto* error = std::get_if<Error>(&claimed)) return *error;
        const auto& receipt = std::get<DispatchReceipt>(claimed);
        const Error uncertain{ ErrorCode::OutcomeUncertain, "Claim or effect requires reconciliation." };
        if (receipt.incidentId != incidentId || receipt.attemptId != attemptId ||
            receipt.recordVersion != before.recordVersion + 1 || receipt.claimedAt != claimTime ||
            expired()) return uncertain;

        const auto reloaded = repository_.load(incidentId);
        const auto* after = std::get_if<IncidentRecord>(&reloaded);
        if (!after || after->recordVersion != receipt.recordVersion ||
            after->incident.revision != incident.revision + 1 || !eligible(*after) ||
            after->attempts.back().id != attemptId ||
            after->attempts.back().preparedAt != attempt.preparedAt) return uncertain;

        const auto sameIdentity = [](const ProcessIdentity& lhs, const ProcessIdentity& rhs) {
            return lhs.controllerSessionId == rhs.controllerSessionId &&
                lhs.generation == rhs.generation && lhs.processId == rhs.processId &&
                lhs.creationToken == rhs.creationToken;
            };
        const auto sameObservation = [&](const ProcessObservation& lhs, const ProcessObservation& rhs) {
            return sameIdentity(lhs.identity, rhs.identity) &&
                lhs.state == rhs.state &&
                lhs.observedAt == rhs.observedAt &&
                lhs.exitCode == rhs.exitCode &&
                lhs.controllerRequestedStop == rhs.controllerRequestedStop;
            };
        const auto sameTarget = [&](const ProcessIdentity& id) {
            return sameIdentity(id, plan.expectedProcess);
            };

        const auto& stored = after->incident.plans.back();
        const auto& decision = after->incident.approvals.back();

        const auto validateEvidence = [&]() -> bool {
            if (stored.evidenceRefs.empty() || stored.evidenceRefs != plan.evidenceRefs) return false;
            std::unordered_set<std::string> seenRefs;
            seenRefs.reserve(stored.evidenceRefs.size());
            for (const auto& refId : stored.evidenceRefs) {
                if (refId.empty() || !seenRefs.insert(refId).second) return false;

                const auto beforeCount = std::count_if(
                    incident.evidence.begin(), incident.evidence.end(),
                    [&](const auto& ev) { return ev.id == refId; });
                const auto afterCount = std::count_if(
                    after->incident.evidence.begin(), after->incident.evidence.end(),
                    [&](const auto& ev) { return ev.id == refId; });
                if (beforeCount != 1 || afterCount != 1) return false;

                const auto beforeIt = std::find_if(
                    incident.evidence.begin(), incident.evidence.end(),
                    [&](const auto& ev) { return ev.id == refId; });
                const auto afterIt = std::find_if(
                    after->incident.evidence.begin(), after->incident.evidence.end(),
                    [&](const auto& ev) { return ev.id == refId; });
                if (beforeIt == incident.evidence.end() || afterIt == after->incident.evidence.end())
                    return false;

                if (beforeIt->kind != afterIt->kind || beforeIt->observedAt != afterIt->observedAt)
                    return false;

                if (beforeIt->kind == EvidenceKind::Process) {
                    const auto* beforeObs = std::get_if<ProcessObservation>(&beforeIt->observation);
                    const auto* afterObs = std::get_if<ProcessObservation>(&afterIt->observation);
                    if (!beforeObs || !afterObs || !sameObservation(*beforeObs, *afterObs))
                        return false;
                }
            }
            return true;
            };

        if (now_() >= stored.expiresAt) return uncertain;
        if (!validateEvidence()) return uncertain;

        if (stored.id != planId || stored.revision != plan.revision || stored.action != plan.action ||
            !sameTarget(stored.expectedProcess) ||
            stored.explanation != plan.explanation || stored.createdAt != plan.createdAt ||
            stored.expiresAt != plan.expiresAt || decision.id != approvalId ||
            decision.operatorLabel != approval.operatorLabel || decision.decidedAt != approval.decidedAt ||
            expired()) {
            return uncertain;
        }

        const auto live = target_.observe();
        const auto* observation = std::get_if<ProcessObservation>(&live);
        if (!observation || observation->controllerRequestedStop || observation->exitCode)
            return uncertain;
        const auto report = rs25::revalidateAfterConfirmedClaim({
            { after->incident, after->recordVersion, incident.revision, after->attempts, true },
            attemptId, planId, plan.revision, approvalId,{ receipt, true },{ *observation, true }, now_() });
        if (!report.valid || report.validatedAction != plan.action || !report.validatedTarget ||
            !sameTarget(*report.validatedTarget) || expired()) return uncertain;
        if (!sameTarget(observation->identity) ||
            !sameIdentity(observation->identity, *report.validatedTarget)) return uncertain;

        const auto command = target_.forceStop(*report.validatedTarget, deadline);
        if (const auto* error = std::get_if<Error>(&command))
            return ExecutionResult{ attemptId, ExecutionOutcome::Uncertain,{}, *error, now_() };

        const auto observed = target_.observe();
        const auto* result = std::get_if<ProcessObservation>(&observed);
        const auto finished = now_();
        if (expired() || !result || result->state != ProcessState::Exited ||
            !sameTarget(result->identity) || !result->controllerRequestedStop ||
            result->observedAt < observation->observedAt || result->observedAt > finished)
            return ExecutionResult{ attemptId, ExecutionOutcome::Uncertain,{}, uncertain, finished };
        return ExecutionResult{ attemptId, ExecutionOutcome::Applied, *result,{}, finished };
    }

} // namespace rivive::p3_draft