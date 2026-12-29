#include "p3_draft.hpp"

#include <algorithm>
#include <set>
#include <tuple>

namespace rivive::p3_draft {

PlanPolicy::PlanPolicy(TargetConfiguration configuration)
    : configuration_(std::move(configuration)) {}

Status PlanPolicy::validate(const RepairPlan& plan, const Incident& incident, UtcTime now) const {
    const bool stop = plan.action == ActionId::ForceStopOwnedTarget;
    const bool followUp = incident.status == IncidentStatus::NeedsReview;
    if (!stop && plan.action != ActionId::StartStoppedOwnedTarget)
        return Error{ErrorCode::Unsupported, "Unsupported recovery action."};
    if ((!followUp && incident.status != IncidentStatus::Diagnosing) || (followUp && stop))
        return Error{ErrorCode::Conflict, "Action unavailable in this proposal phase."};
    if (configuration_.executablePath.empty() || !configuration_.loopbackPort ||
        incident.id.empty() || !incident.revision || plan.incidentId != incident.id ||
        plan.id.empty() || !plan.revision || plan.explanation.empty() ||
        plan.createdAt < incident.detectedAt || plan.createdAt > now || plan.expiresAt <= plan.createdAt)
        return Error{ErrorCode::InvalidArgument, "Invalid target or proposal metadata."};
    if (now >= plan.expiresAt)
        return Error{ErrorCode::Expired, "Plan expired."};

    const auto& target = plan.expectedProcess;
    if (target.controllerSessionId.empty() || !target.generation || !target.processId || target.creationToken.empty())
        return Error{ErrorCode::NotOwner, "Incomplete process lifetime."};
    const auto owns = [&](const ProcessIdentity& p) {
        return p.controllerSessionId == target.controllerSessionId && p.generation == target.generation &&
               p.processId == target.processId && p.creationToken == target.creationToken;
    };
    std::set<PlanId> planIds;
    Version lastRevision = 0;
    for (const auto& prior : incident.plans) {
        if (prior.incidentId != incident.id || prior.id.empty() || !planIds.insert(prior.id).second ||
            prior.id == plan.id || prior.revision <= lastRevision || prior.revision >= plan.revision ||
            prior.createdAt > plan.createdAt)
            return Error{ErrorCode::Conflict, "Proposal must have a fresh identity and revision."};
        lastRevision = prior.revision;
        if (!stop && !followUp && prior.action == ActionId::ForceStopOwnedTarget)
            return Error{ErrorCode::Conflict, "A prior stop cannot be treated as an unexpected exit."};
    }

    if (incident.kind != ((stop || followUp) ? IncidentKind::HttpErrorResponse : IncidentKind::ProcessExited))
        return Error{ErrorCode::Unsupported, "Unsupported incident and action pairing."};

    const Error stale{ErrorCode::Stale, "Missing, ambiguous or outdated evidence."};
    // Evidence used now may be exactly five seconds old. Saturate at the
    // clock minimum rather than subtracting arbitrary signed timestamps.
    constexpr auto maxAge = std::chrono::seconds{5};
    const auto oldest = now < UtcTime::min() + maxAge ? UtcTime::min() : now - maxAge;
    std::set<EvidenceId> ids;
    for (const auto& e : incident.evidence) {
        if (e.id.empty() || !ids.insert(e.id).second || e.observedAt > plan.createdAt ||
            (!followUp && e.observedAt < oldest))
            return stale;
    }
    std::set<EvidenceId> refs;
    for (const auto& ref : plan.evidenceRefs) {
        if (!ids.count(ref) || !refs.insert(ref).second)
            return stale;
    }

    if (followUp) {
        // P03 uses append order as well as UTC. Millisecond timestamps may tie.
        if (incident.plans.empty() || incident.approvals.empty() || incident.evidence.size() < 2)
            return stale;
        const auto& previous = incident.plans.back();
        const auto& decision = incident.approvals.back();
        if (previous.action != ActionId::ForceStopOwnedTarget || !owns(previous.expectedProcess) ||
            previous.evidenceRefs.empty() || previous.createdAt < incident.detectedAt ||
            decision.id.empty() || decision.decision != ApprovalDecision::Approve ||
            decision.incidentId != incident.id || !decision.incidentRevision ||
            decision.incidentRevision >= incident.revision ||
            // Claim and StopConfirmed each advanced the incident at least once.
            // The immutable repository, not a fixed revision gap, binds the original decision.
            incident.revision - decision.incidentRevision < 2 || decision.planId != previous.id ||
            decision.planRevision != previous.revision || decision.decidedAt < previous.createdAt ||
            decision.decidedAt >= previous.expiresAt)
            return Error{ErrorCode::ApprovalRequired, "Missing prior approval for this exact stop."};
        for (const auto& prior : incident.approvals) {
            if (&prior != &decision && (prior.id == decision.id || prior.planId == previous.id))
                return Error{ErrorCode::Conflict, "Ambiguous stop decision."};
        }

        const auto& confirmation = incident.evidence[incident.evidence.size() - 2];
        const auto& audit = incident.evidence.back();
        // Recheck the original stop proposal, not just the existence of its
        // references. The evidence prefix must support the exact owned running
        // generation, distinct reliable HTTP responses and original proposal
        // timeline. The two later records must never justify the earlier stop.
        // Use the historical approval time so an otherwise valid expired stop
        // plan is not rejected merely because the separate start is later.
        auto stopHistory = incident;
        stopHistory.status = IncidentStatus::Diagnosing;
        stopHistory.plans.pop_back();
        stopHistory.evidence.resize(stopHistory.evidence.size() - 2);
        if (confirmation.observedAt < oldest || audit.observedAt < oldest)
            return stale;
        if (!incident.ruleAudits.empty()) {
            const auto& prior = incident.ruleAudits.back();
            if (prior.rulesetVersion.empty() || prior.matchedRuleId != "RS25-R2" ||
                prior.evidenceRefs != previous.evidenceRefs || prior.evaluatedAt > decision.decidedAt ||
                std::any_of(stopHistory.evidence.begin(), stopHistory.evidence.end(),
                            [&](const Evidence& e) { return e.observedAt > prior.evaluatedAt; }))
                return stale;
        }
        const auto priorProof = validate(previous, stopHistory, decision.decidedAt);
        if (const auto* error = std::get_if<Error>(&priorProof))
            return *error;
        const auto* stopped = std::get_if<ProcessObservation>(&confirmation.observation);
        const auto* db = std::get_if<DatabaseCheck>(&audit.observation);
        if (plan.evidenceRefs.size() != 2 || plan.evidenceRefs[0] != confirmation.id ||
            plan.evidenceRefs[1] != audit.id || confirmation.kind != EvidenceKind::Process ||
            !stopped || !owns(stopped->identity) || stopped->state != ProcessState::Exited ||
            !stopped->controllerRequestedStop || stopped->observedAt != confirmation.observedAt ||
            stopped->observedAt < decision.decidedAt)
            return stale;
        if (audit.kind != EvidenceKind::Database || !db || !owns(db->checkedGeneration) ||
            db->configuredDatabaseKey.empty() || db->configuredDatabaseKey != configuration_.bookingDatabasePath ||
            db->checkedAt != audit.observedAt || db->checkedAt < stopped->observedAt ||
            !db->writersConfirmedStopped || db->integrity != CheckOutcome::Passed ||
            db->foreignKeys != CheckOutcome::Passed)
            return Error{ErrorCode::Stale, "No matching post-stop SQLite verification."};
        return std::monostate{};
    }

    // Only the reviewed P01 and P02 evidence shapes support diagnostic proposals.
    const Evidence* process = nullptr;
    std::set<std::pair<std::uint16_t, std::uint64_t>> requests;
    for (const auto& e : incident.evidence) {
        if (e.kind == EvidenceKind::Process) {
            const auto* p = std::get_if<ProcessObservation>(&e.observation);
            if (!p || !owns(p->identity) || p->observedAt != e.observedAt || p->controllerRequestedStop ||
                p->state != (stop ? ProcessState::Running : ProcessState::Exited) || (stop && p->exitCode))
                return stale;
            if (!process || process->observedAt <= e.observedAt)
                process = &e;
            continue;
        }

        const auto* http = std::get_if<HttpObservation>(&e.observation);
        if (!stop || e.kind != EvidenceKind::Http || !http || !refs.count(e.id) ||
            http->observedAt != e.observedAt || http->outcome != HttpOutcome::Completed ||
            http->captureUncertain || !http->requestOrdinal || !http->statusCode ||
            *http->statusCode < 500 || *http->statusCode > 599 ||
            (http->method != HttpMethod::Get && http->method != HttpMethod::Post))
            return stale;

        // RS-07 bounds a single monotonic measurement. The byte limit is reported
        // by RS-11 as ObservationLimitExceeded. Neither value is an approval TTL.
        if (http->observedInterval && (http->observedInterval->count() < 0 ||
            *http->observedInterval > std::chrono::milliseconds{2000}))
            return Error{ErrorCode::LimitExceeded, "Unusable HTTP observation interval."};
        const auto& flow = http->flow;
        const auto& snapshot = http->ownerSnapshot;
        if (flow.clientAddress != "127.0.0.1" || flow.serverAddress != "127.0.0.1" ||
            !flow.clientPort || flow.serverPort != configuration_.loopbackPort ||
            !snapshot || snapshot->attribution != Attribution::SnapshotCandidate ||
            !snapshot->expectedTarget || !owns(*snapshot->expectedTarget) ||
            snapshot->queryStartedAt < oldest ||
            snapshot->queryStartedAt > snapshot->queryFinishedAt || snapshot->queryFinishedAt > plan.createdAt ||
            snapshot->flow.clientAddress != flow.clientAddress || snapshot->flow.clientPort != flow.clientPort ||
            snapshot->flow.serverAddress != flow.serverAddress || snapshot->flow.serverPort != flow.serverPort)
            return stale;
        // Both addresses and the server port are fixed above.
        if (!requests.emplace(flow.clientPort, http->requestOrdinal).second)
            return stale;
    }
    if (!process || !refs.count(process->id) || refs.size() != requests.size() + 1 ||
        (stop && requests.size() < 2))
        return stale;
    return std::monostate{};
}

Status PlanPolicy::revalidate(const RepairPlan& plan, const Approval& approval, const Incident& incident,
                              const ProcessObservation& current, UtcTime now) const {
    // Pre-claim only. A successful check neither changes state nor permits dispatch.
    if (incident.status != IncidentStatus::AwaitingApproval || incident.plans.empty())
        return Error{ErrorCode::Conflict, "No current proposal awaiting approval."};
    const auto identity = [](const ProcessIdentity& p) {
        return std::tie(p.controllerSessionId, p.generation, p.processId, p.creationToken);
    };
    const auto& stored = incident.plans.back();
    if (plan.id != stored.id || plan.incidentId != stored.incidentId || plan.revision != stored.revision ||
        plan.action != stored.action || identity(plan.expectedProcess) != identity(stored.expectedProcess) ||
        plan.evidenceRefs != stored.evidenceRefs || plan.createdAt != stored.createdAt ||
        plan.expiresAt != stored.expiresAt || plan.explanation != stored.explanation)
        return Error{ErrorCode::Conflict, "Plan differs from the current record."};

    const Error denied{ErrorCode::ApprovalRequired, "A fresh matching approval is required."};
    if (approval.id.empty() || approval.decision != ApprovalDecision::Approve ||
        approval.incidentId != incident.id || approval.incidentRevision != incident.revision ||
        approval.planId != plan.id || approval.planRevision != plan.revision ||
        approval.decidedAt < plan.createdAt || approval.decidedAt > now)
        return denied;

    // The incoming decision can be checked before preparation, or again as
    // the exact last stored decision. A second decision cannot replace it.
    bool prepared = false;
    for (const auto& prior : incident.approvals) {
        if (prior.id == approval.id || prior.planId == plan.id) {
            if (&prior != &incident.approvals.back() || prior.id != approval.id ||
                prior.planId != approval.planId || prior.planRevision != approval.planRevision ||
                prior.incidentId != approval.incidentId || prior.incidentRevision != approval.incidentRevision ||
                prior.decision != approval.decision || prior.decidedAt != approval.decidedAt ||
                prior.operatorLabel != approval.operatorLabel)
                return denied;
            prepared = true;
        } else if (prior.incidentId != incident.id || prior.incidentRevision >= approval.incidentRevision ||
                   prior.decidedAt > approval.decidedAt) {
            return denied;
        }
    }

    const bool stop = plan.action == ActionId::ForceStopOwnedTarget;
    if (identity(current.identity) != identity(plan.expectedProcess) ||
        current.state != (stop ? ProcessState::Running : ProcessState::Exited) ||
        current.observedAt < approval.decidedAt || current.observedAt > now ||
        (stop && (current.controllerRequestedStop || current.exitCode)))
        return Error{ErrorCode::Stale, "Target lifetime, state or observation changed."};

    // A proposal may be checked directly. If the coordinator has recorded
    // a diagnosis, the latest one must still support this approval.
    if (!incident.ruleAudits.empty()) {
        const auto& audit = incident.ruleAudits.back();
        if (audit.rulesetVersion.empty() || audit.evidenceRefs != plan.evidenceRefs ||
            audit.evaluatedAt > approval.decidedAt ||
            std::any_of(incident.evidence.begin(), incident.evidence.end(), [&](const Evidence& e) {
                return e.observedAt > audit.evaluatedAt;
            }) ||
            (stop && audit.matchedRuleId != "RS25-R2") ||
            (!stop && !current.controllerRequestedStop && audit.matchedRuleId != "RS25-R1") ||
            (current.controllerRequestedStop && audit.matchedRuleId.has_value()))
            return Error{ErrorCode::Stale, "Diagnosis no longer matches the plan."};
    }

    // PlanReady/StartPlanReady advance the incident revision once. Undo that
    // proposal transition in the private validation view, so a prior approval
    // cannot become eligible just because the new plan advanced the revision.
    // The fresh approval above remains bound to the current stored revision.
    if (incident.revision <= 1)
        return denied;
    auto history = incident;
    --history.revision;
    history.plans.pop_back();
    if (!history.ruleAudits.empty()) {
        history.ruleAudits.pop_back();
        if (current.controllerRequestedStop && history.ruleAudits.empty())
            return denied;
    }
    if (prepared)
        history.approvals.pop_back();
    history.status = current.controllerRequestedStop ? IncidentStatus::NeedsReview : IncidentStatus::Diagnosing;
    return validate(plan, history, now);
}

} // namespace rivive::p3_draft
