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

            if (liveObs.state != ProcessState::Running) { continue; } auto currentSnap = connectionObserver_.snapshot(http->flow, verifiedOwned); const auto* freshSnap = std::get_if<ConnectionSnapshot>(&currentSnap); if (!freshSnap || freshSnap->attribution != Attribution::SnapshotCandidate || !freshSnap->expectedTarget || !sameIdentity(*freshSnap->expectedTarget, verifiedOwned) || !sameFlow(freshSnap->flow, http->flow) || freshSnap->queryStartedAt > freshSnap->queryFinishedAt) { continue; } verifiedHttpIds.push_back(ev.id);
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
    if (std::any_of(incident.plans.begin(), incident.plans.end(),
                    [&](const RepairPlan& p) { return p.id == newStartPlanId; })) {
        return Error{ErrorCode::Conflict, "Start plan ID must be distinct from prior plans."};
    }
    if (!allPossibleWritersStopped) {
        return Error{ErrorCode::Conflict, "Cannot propose start while writers may still be active."};
    }
    auto obsResult = processOwner_.observe();
    if (const auto* err = std::get_if<Error>(&obsResult)) {
        return *err;
    }
    const auto& obs = std::get<ProcessObservation>(obsResult);
    if (obs.state != ProcessState::Exited || !sameIdentity(obs.identity, stoppedGeneration)) {
        return Error{ErrorCode::NotOwner, "Stopped process generation does not match confirmed exited owner."};
    }
    if (configuredDatabaseKey.empty() ||
        freshDbCheck.configuredDatabaseKey != configuredDatabaseKey ||
        !sameIdentity(freshDbCheck.checkedGeneration, stoppedGeneration) ||
        !freshDbCheck.writersConfirmedStopped ||
        freshDbCheck.integrity != CheckOutcome::Passed ||
        freshDbCheck.foreignKeys != CheckOutcome::Passed ||
        freshDbCheck.checkedAt < windowStart || freshDbCheck.checkedAt > now) {
        return Error{ErrorCode::Conflict, "Fresh read-only SQLite integrity/FK check failed or mismatched."};
    }

    RepairPlan startPlan{
        newStartPlanId,
        incident.id,
        newPlanRevision,
        ActionId::StartStoppedOwnedTarget,
        stoppedGeneration,
        {},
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
