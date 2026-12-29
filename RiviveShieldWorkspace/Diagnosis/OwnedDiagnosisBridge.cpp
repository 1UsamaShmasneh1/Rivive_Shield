#include "OwnedDiagnosisBridge.h"
#include <algorithm>
#include <utility>

namespace rivive::rs25 {
namespace {
using namespace p3_draft;

bool sameIdentity(const ProcessIdentity& a, const ProcessIdentity& b) {
    return a.controllerSessionId == b.controllerSessionId &&
           a.generation == b.generation &&
           a.processId == b.processId &&
           a.creationToken == b.creationToken;
}

bool sameFlow(const FlowKey& a, const FlowKey& b) {
    return a.clientAddress == b.clientAddress &&
           a.clientPort == b.clientPort &&
           a.serverAddress == b.serverAddress &&
           a.serverPort == b.serverPort;
}
} // namespace

OwnedDiagnosisBridge::OwnedDiagnosisBridge(
    OwnedDemoProcess& processOwner,
    const ConnectionObserver& connectionObserver,
    const PlanPolicy& policy)
    : processOwner_(processOwner),
      connectionObserver_(connectionObserver),
      policy_(policy) {}

Result<DiagnosisResult> OwnedDiagnosisBridge::diagnoseAndPropose(
    const Incident& incident,
    std::uint16_t loopbackPort,
    const std::string& configuredDatabaseKey,
    UtcTime windowStart,
    UtcTime now,
    bool observationLimitExceeded,
    std::size_t repeatedErrorThreshold,
    const PlanId& newPlanId,
    Version newPlanRevision,
    UtcTime expiresAt) {

    auto liveObsResult = processOwner_.observe();
    if (const auto* err = std::get_if<Error>(&liveObsResult)) {
        return *err;
    }
    const auto& liveObs = std::get<ProcessObservation>(liveObsResult);
    const ProcessIdentity& verifiedOwned = liveObs.identity;

    if (verifiedOwned.controllerSessionId.empty() || verifiedOwned.generation == 0 ||
        verifiedOwned.processId == 0 || verifiedOwned.creationToken.empty() ||
        liveObs.state == ProcessState::Unknown || liveObs.state == ProcessState::NotStarted) {
        return Error{ErrorCode::NotOwner, "No verified owned process generation is active."};
    }

    std::vector<EvidenceId> verifiedHttpIds;
    for (const auto& ev : incident.evidence) {
        if (ev.kind != EvidenceKind::Http) continue;
        const auto* http = std::get_if<HttpObservation>(&ev.observation);
        if (!http || !http->ownerSnapshot || !http->ownerSnapshot->expectedTarget) continue;

        const auto& snap = *http->ownerSnapshot;
        if (snap.attribution == Attribution::SnapshotCandidate &&
            sameIdentity(*snap.expectedTarget, verifiedOwned) &&
            sameFlow(snap.flow, http->flow) &&
            http->flow.serverPort == loopbackPort &&
            http->flow.clientAddress == "127.0.0.1" &&
            http->flow.serverAddress == "127.0.0.1" &&
            windowStart <= snap.queryStartedAt &&
            snap.queryFinishedAt <= now &&
            snap.queryStartedAt <= snap.queryFinishedAt) {

            if (liveObs.state != ProcessState::Running) continue;
            auto currentSnap = connectionObserver_.snapshot(http->flow, verifiedOwned);
            const auto* freshSnap = std::get_if<ConnectionSnapshot>(&currentSnap);
            if (!freshSnap || freshSnap->attribution != Attribution::SnapshotCandidate ||
                !freshSnap->expectedTarget || !sameIdentity(*freshSnap->expectedTarget, verifiedOwned) ||
                !sameFlow(freshSnap->flow, http->flow) ||
                freshSnap->queryStartedAt < windowStart ||
                freshSnap->queryStartedAt > freshSnap->queryFinishedAt) continue;
            verifiedHttpIds.push_back(ev.id);
        }
    }

    const Input compiledInput{
        incident,
        verifiedOwned,
        loopbackPort,
        configuredDatabaseKey,
        windowStart,
        now,
        verifiedHttpIds,
        observationLimitExceeded,
        repeatedErrorThreshold
    };

    const ValidatePlan policyValidator = [this](const RepairPlan& plan, const Incident& inc, UtcTime t) -> Status {
        return policy_.validate(plan, inc, t);
    };

    if (incident.kind == IncidentKind::ProcessExited &&
        (liveObs.state != ProcessState::Exited || liveObs.controllerRequestedStop)) {
        auto audit = evaluate(compiledInput).audit;
        audit.matchedRuleId.reset();
        return DiagnosisResult{incident.kind, std::nullopt, std::move(audit),
                               "Live process state does not confirm an unexpected exit."};
    }
    return buildProposal(compiledInput, newPlanId, newPlanRevision, expiresAt, policyValidator);
}

Result<RepairPlan> OwnedDiagnosisBridge::proposePostStopStart(
    const Incident& incident,
    const ProcessIdentity& stoppedGeneration,
    const std::string& configuredDatabaseKey,
    const DatabaseCheck& freshDbCheck,
    bool allPossibleWritersStopped,
    UtcTime windowStart,
    UtcTime now,
    const PlanId& newStartPlanId,
    Version newPlanRevision,
    UtcTime expiresAt) {

    if (incident.id.empty() || incident.status != IncidentStatus::NeedsReview) {
        return Error{ErrorCode::Conflict, "Post-stop start requires incident in NeedsReview state."};
    }
    if (newStartPlanId.empty() || newPlanRevision == 0 || expiresAt <= now || windowStart >= now) {
        return Error{ErrorCode::InvalidArgument, "Invalid start plan identity, revision, or timestamps."};
    }
    if (incident.plans.empty() || std::any_of(incident.plans.begin(), incident.plans.end(),
            [&](const RepairPlan& p) { return p.id == newStartPlanId || p.revision >= newPlanRevision; })) {
        return Error{ErrorCode::Conflict, "A fresh start plan and revision must follow the stop plan."};
    }
    const auto& stop = incident.plans.back();
    if (stop.action != ActionId::ForceStopOwnedTarget || stop.incidentId != incident.id ||
        stop.id.empty() || stop.revision == 0 || !sameIdentity(stop.expectedProcess, stoppedGeneration)) {
        return Error{ErrorCode::Conflict, "The prior plan does not identify this stopped target."};
    }
    const auto approved = std::find_if(incident.approvals.rbegin(), incident.approvals.rend(),
        [&](const Approval& a) { return a.planId == stop.id && a.planRevision == stop.revision; });
    if (approved == incident.approvals.rend() || approved->id.empty() ||
        approved->incidentId != incident.id || approved->decision != ApprovalDecision::Approve ||
        approved->incidentRevision == 0 || approved->incidentRevision >= incident.revision ||
        approved->decidedAt < stop.createdAt || approved->decidedAt >= stop.expiresAt) {
        return Error{ErrorCode::ApprovalRequired, "The stopped generation lacks a matching stop approval."};
    }
    if (!allPossibleWritersStopped) {
        return Error{ErrorCode::Conflict, "Cannot propose start while writers may still be active."};
    }
    auto obsResult = processOwner_.observe();
    if (const auto* err = std::get_if<Error>(&obsResult)) {
        return *err;
    }
    const auto& obs = std::get<ProcessObservation>(obsResult);
    if (obs.state != ProcessState::Exited || !obs.controllerRequestedStop ||
        !sameIdentity(obs.identity, stoppedGeneration)) {
        return Error{ErrorCode::NotOwner, "Stopped process generation does not match confirmed exited owner."};
    }
    const auto confirmation = std::find_if(incident.evidence.rbegin(), incident.evidence.rend(),
        [](const Evidence& e) { return e.kind == EvidenceKind::Process; });
    if (confirmation == incident.evidence.rend() || confirmation->id.empty())
        return Error{ErrorCode::Conflict, "Missing stop confirmation evidence."};
    const auto* stopped = std::get_if<ProcessObservation>(&confirmation->observation);
    if (!stopped || stopped->state != ProcessState::Exited || !stopped->controllerRequestedStop ||
        !sameIdentity(stopped->identity, stoppedGeneration) || stopped->observedAt < approved->decidedAt ||
        stopped->observedAt != confirmation->observedAt || freshDbCheck.checkedAt < stopped->observedAt)
        return Error{ErrorCode::Conflict, "SQLite verification must follow the exact confirmed stop."};
    if (configuredDatabaseKey.empty() ||
        freshDbCheck.configuredDatabaseKey != configuredDatabaseKey ||
        !sameIdentity(freshDbCheck.checkedGeneration, stoppedGeneration) ||
        !freshDbCheck.writersConfirmedStopped ||
        freshDbCheck.integrity != CheckOutcome::Passed ||
        freshDbCheck.foreignKeys != CheckOutcome::Passed ||
        freshDbCheck.checkedAt < windowStart || freshDbCheck.checkedAt > now) {
        return Error{ErrorCode::Conflict, "Fresh read-only SQLite integrity/FK check failed or mismatched."};
    }

    // Evidence is append-only. Equal timestamp precision does not establish order.
    const auto audit = std::find_if(incident.evidence.rbegin(), confirmation,
        [](const Evidence& e) { return e.kind == EvidenceKind::Database; });
    if (audit == confirmation || audit->id.empty() || audit->id == confirmation->id)
        return Error{ErrorCode::Conflict, "No distinct database evidence recorded after the stop."};
    const auto* recorded = std::get_if<DatabaseCheck>(&audit->observation);
    if (!recorded || recorded->checkedAt != audit->observedAt ||
        recorded->checkedAt != freshDbCheck.checkedAt ||
        recorded->configuredDatabaseKey != freshDbCheck.configuredDatabaseKey ||
        !sameIdentity(recorded->checkedGeneration, freshDbCheck.checkedGeneration) ||
        recorded->writersConfirmedStopped != freshDbCheck.writersConfirmedStopped ||
        recorded->integrity != freshDbCheck.integrity || recorded->foreignKeys != freshDbCheck.foreignKeys ||
        recorded->sanitizedDetail != freshDbCheck.sanitizedDetail)
        return Error{ErrorCode::Conflict, "Latest stored database check differs from the supplied check."};
    if (std::count_if(incident.evidence.begin(), incident.evidence.end(), [&](const Evidence& e) {
            return e.id == confirmation->id || e.id == audit->id;
        }) != 2)
        return Error{ErrorCode::Conflict, "Stop and database evidence IDs must be unique."};

    RepairPlan startPlan{
        newStartPlanId,
        incident.id,
        newPlanRevision,
        ActionId::StartStoppedOwnedTarget,
        stoppedGeneration,
        {confirmation->id, audit->id},
        now,
        expiresAt,
        "Confirmed stop with all writers halted and fresh read-only SQLite checks passed. Separate start approval required."
    };

    Status policyStatus = policy_.validate(startPlan, incident, now);
    if (const auto* policyErr = std::get_if<Error>(&policyStatus)) {
        return *policyErr;
    }
    return startPlan;
}

} // namespace rivive::rs25
