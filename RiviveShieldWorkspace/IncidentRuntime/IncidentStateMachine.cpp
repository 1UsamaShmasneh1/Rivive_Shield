#include "p3_draft.hpp"
#include <algorithm>
#include <limits>

namespace rivive::p3_draft {
Result<Transition> IncidentStateMachine::apply(const IncidentRecord& record, const IncidentEvent& event) const {
    using S = IncidentStatus;
    const auto& i = record.incident;
    const auto from = i.status;
    if (event.incidentId.empty() || event.incidentId != i.id || event.id.empty() ||
        std::find(record.acceptedEventIds.begin(), record.acceptedEventIds.end(), event.id) != record.acceptedEventIds.end())
        return Error{ErrorCode::Conflict, "Event address or identity conflict"};
    if (event.expectedRevision != i.revision || i.revision == 0 || i.revision == std::numeric_limits<Version>::max())
        return Error{ErrorCode::Stale, "Expected incident revision no longer current"};
    const Error deny{ErrorCode::Conflict, "Transition rejected by the incident policy"};
    if (from == S::Recovered || from == S::Declined || from == S::Unresolved) return deny;
    const auto to = [&](S state, const char* name) {
        return Transition{from, state, i.revision + 1, name};
    };
    const auto same = [](const ProcessIdentity& a, const ProcessIdentity& b) {
        return !a.controllerSessionId.empty() && a.controllerSessionId == b.controllerSessionId &&
               a.generation && a.generation == b.generation && a.processId && a.processId == b.processId &&
               !a.creationToken.empty() && a.creationToken == b.creationToken;
    };
    const RepairAttempt* active = nullptr;
    bool uncertain = false;
    for (const auto& a : record.attempts) {
        if (a.status == AttemptStatus::Uncertain) uncertain = true;
        if (a.status == AttemptStatus::Prepared && std::any_of(record.preparedTerminations.begin(),
            record.preparedTerminations.end(), [&](const auto& t) { return t.attemptId == a.id; })) continue;
        if (a.status == AttemptStatus::Prepared || a.status == AttemptStatus::Dispatching) {
            if (active) return deny;
            active = &a;
        }
    }
    if (const auto* e = std::get_if<Evidence>(&event.payload)) {
        if (e->id.empty()) return Error{ErrorCode::InvalidArgument, "Missing observation identity"};
        if (std::any_of(i.evidence.begin(), i.evidence.end(),
                [&](const auto& x){ return e->id == x.id; })) return deny;
        const auto* p = std::get_if<ProcessObservation>(&e->observation);
        const auto* h = std::get_if<HttpObservation>(&e->observation);
        const auto* d = std::get_if<DatabaseCheck>(&e->observation);
        if ((e->kind == EvidenceKind::Process && p && e->observedAt == p->observedAt) ||
            (e->kind == EvidenceKind::Http && h && e->observedAt == h->observedAt) ||
            (e->kind == EvidenceKind::Database && d && e->observedAt == d->checkedAt) ||
            (e->kind == EvidenceKind::Failure && std::holds_alternative<Error>(e->observation)))
            return to(from, "AppendObservation");
        return Error{ErrorCode::InvalidArgument, "Mismatched observation"};
    }
    if (uncertain) return deny;
    if (const auto* x = std::get_if<ExecutionResult>(&event.payload)) {
        if (from != S::Executing || !active || active->status != AttemptStatus::Dispatching ||
            !active->dispatchClaimedAt || x->attemptId != active->id || i.plans.empty() ||
            x->finishedAt < *active->dispatchClaimedAt || event.observedAt < x->finishedAt) return deny;
        const auto& plan = i.plans.back();
        if (active->incidentId != i.id || active->planId != plan.id || active->planRevision != plan.revision) return deny;
        if (x->outcome == ExecutionOutcome::Uncertain) return to(S::NeedsReview, "ActionUncertain");
        if (x->outcome == ExecutionOutcome::KnownFailure) {
            if (x->failure && x->failure->code == ErrorCode::OutcomeUncertain) return deny;
            return to(S::NeedsReview, "ActionFailed");
        }
        if (!x->resultingProcess || x->failure || x->outcome != ExecutionOutcome::Applied) return deny;
        const auto& p = *x->resultingProcess;
        if (p.observedAt < *active->dispatchClaimedAt || p.observedAt > x->finishedAt) return deny;
        if (plan.action == ActionId::ForceStopOwnedTarget && p.state == ProcessState::Exited &&
            p.controllerRequestedStop && same(p.identity, plan.expectedProcess))
            return to(S::NeedsReview, "StopConfirmed");
        if (plan.action == ActionId::StartStoppedOwnedTarget && p.state == ProcessState::Running &&
            !p.controllerRequestedStop && p.identity.controllerSessionId == plan.expectedProcess.controllerSessionId &&
            p.identity.generation > plan.expectedProcess.generation && p.identity.processId &&
            !p.identity.creationToken.empty() && p.identity.creationToken != plan.expectedProcess.creationToken)
            return to(S::Verifying, "StartConfirmed");
        return deny;
    }
    if (active) return deny;
    if (const auto* c = std::get_if<ControlEvent>(&event.payload)) {
        if (c->kind == ControlEventKind::BeginDiagnosis && !c->proposedPlan && from == S::Detected)
            return to(S::Diagnosing, "BeginDiagnosis");
        if (c->kind == ControlEventKind::PlanInvalidated && !c->proposedPlan && from == S::AwaitingApproval)
            return to(S::Diagnosing, "PlanInvalidated");
        if (c->kind == ControlEventKind::ManualStopProposal && c->proposedPlan && from != S::Executing &&
            c->proposedPlan->incidentId == i.id && c->proposedPlan->action == ActionId::ForceStopOwnedTarget &&
            !c->proposedPlan->id.empty() && c->proposedPlan->createdAt <= event.observedAt &&
            event.observedAt < c->proposedPlan->expiresAt) {
            const auto latest = std::find_if(i.evidence.rbegin(), i.evidence.rend(),
                [](const auto& e) {return e.kind == EvidenceKind::Process;});
            if (latest == i.evidence.rend()) return deny;
            const auto* p = std::get_if<ProcessObservation>(&latest->observation);
            const auto& proposal = *c->proposedPlan;
            if (!p || p->state != ProcessState::Running || p->observedAt != latest->observedAt ||
                p->observedAt > proposal.createdAt || !same(p->identity, proposal.expectedProcess) ||
                proposal.revision == 0 || std::any_of(i.plans.begin(), i.plans.end(), [&](const RepairPlan& old) {
                    return old.id == proposal.id || old.revision >= proposal.revision;
                })) return deny;
            // Delivery order can differ from observation time. Require a fresh sample after contradictory evidence.
            if (std::any_of(i.evidence.begin(), i.evidence.end(), [&](const Evidence& evidence) {
                if (evidence.kind != EvidenceKind::Process || evidence.observedAt < latest->observedAt) return false;
                const auto* other = std::get_if<ProcessObservation>(&evidence.observation);
                return !other || other->state != ProcessState::Running || !same(other->identity, p->identity);
            })) return deny;
            if (std::find(proposal.evidenceRefs.begin(), proposal.evidenceRefs.end(), latest->id) ==
                proposal.evidenceRefs.end()) return deny;
            // A later confirmed stop or start supersedes an earlier running observation.
            if (!record.executions.empty() && record.executions.back().resultingProcess) {
                const auto& result = *record.executions.back().resultingProcess;
                if (result.observedAt >= p->observedAt &&
                    (result.state != ProcessState::Running || !same(result.identity, p->identity))) return deny;
            }
            return to(S::Diagnosing, "ManualStopProposal");
        }
        return deny;
    }
    if (const auto* d = std::get_if<DiagnosisResult>(&event.payload)) {
        if (d->kind != i.kind || d->audit.rulesetVersion.empty()) return deny;
        if (!d->proposedPlan) {
            if (from == S::Diagnosing) return to(S::Unresolved, "NoPlan");
            return deny;
        }
        const auto& plan = *d->proposedPlan;
        if (plan.id.empty() || plan.incidentId != i.id || !plan.revision || plan.createdAt > event.observedAt ||
            plan.expiresAt <= event.observedAt || plan.evidenceRefs.empty() || plan.evidenceRefs != d->audit.evidenceRefs ||
            std::any_of(i.plans.begin(), i.plans.end(), [&](const auto& p){return p.id == plan.id || p.revision >= plan.revision;}))
            return deny;
        const ProcessObservation* observed = nullptr;
        const DatabaseCheck* db = nullptr;
        for (const auto& ref : plan.evidenceRefs) {
            const auto found = std::find_if(i.evidence.begin(), i.evidence.end(), [&](const auto& e){return e.id == ref;});
            if (found == i.evidence.end() || found->observedAt > plan.createdAt) return deny;
            if (found->kind == EvidenceKind::Process) observed = std::get_if<ProcessObservation>(&found->observation);
            if (found->kind == EvidenceKind::Database) db = std::get_if<DatabaseCheck>(&found->observation);
        }
        if (!observed || !same(observed->identity, plan.expectedProcess)) return deny;
        if (from == S::Diagnosing && !observed->controllerRequestedStop &&
            ((plan.action == ActionId::ForceStopOwnedTarget && observed->state == ProcessState::Running &&
              d->audit.matchedRuleId == "RS25-R2") ||
             (plan.action == ActionId::StartStoppedOwnedTarget && observed->state == ProcessState::Exited &&
              d->audit.matchedRuleId == "RS25-R1")))
            return to(S::AwaitingApproval, "PlanReady");
        if (from == S::NeedsReview && plan.action == ActionId::StartStoppedOwnedTarget &&
            observed->state == ProcessState::Exited && observed->controllerRequestedStop &&
            !record.executions.empty() && record.executions.back().outcome == ExecutionOutcome::Applied &&
            record.executions.back().resultingProcess &&
            same(record.executions.back().resultingProcess->identity, observed->identity) &&
            record.executions.back().resultingProcess->state == ProcessState::Exited &&
            db && db->writersConfirmedStopped && db->checkedAt >= observed->observedAt &&
            !db->configuredDatabaseKey.empty() && same(db->checkedGeneration, observed->identity) &&
            db->integrity == CheckOutcome::Passed && db->foreignKeys == CheckOutcome::Passed)
            return to(S::AwaitingApproval, "StartPlanReady");
        return deny;
    }
    if (const auto* a = std::get_if<Approval>(&event.payload)) {
        if (from != S::AwaitingApproval || i.plans.empty() || a->incidentRevision != i.revision ||
            a->incidentId != i.id || a->id.empty() || a->decidedAt > event.observedAt ||
            std::any_of(i.approvals.begin(), i.approvals.end(), [&](const auto& prior){return prior.id == a->id;}))
            return deny;
        const auto& plan = i.plans.back();
        if (a->planId != plan.id || a->planRevision != plan.revision || a->decidedAt < plan.createdAt ||
            event.observedAt >= plan.expiresAt) return deny;
        if (a->decision == ApprovalDecision::Reject) return to(S::Declined, "Reject");
        // Only claimDispatch can produce Executing. A prepared approval is a record-only write.
        if (a->decision == ApprovalDecision::Approve)
            return Transition{from, from, i.revision, "Prepare"};
        return deny;
    }
    if (const auto* v = std::get_if<VerificationBatch>(&event.payload)) {
        if (from != S::Verifying || record.attempts.empty() || record.executions.empty() || i.plans.empty() ||
            v->attemptId != record.attempts.back().id || v->attemptId != record.executions.back().attemptId ||
            record.attempts.back().status != AttemptStatus::Succeeded ||
            i.plans.back().action != ActionId::StartStoppedOwnedTarget) return deny;
        const auto& x = record.executions.back();
        const auto& plan = i.plans.back();
        const auto& a = record.attempts.back();
        if (x.outcome != ExecutionOutcome::Applied || !x.resultingProcess ||
            a.planId != plan.id || a.planRevision != plan.revision || a.incidentId != i.id ||
            x.resultingProcess->state != ProcessState::Running || event.observedAt < x.finishedAt) return deny;
        if (v->processCheck != CheckOutcome::Passed || v->databaseCheck != CheckOutcome::Passed ||
            v->functionalCheck != CheckOutcome::Passed) return to(S::NeedsReview, "VerificationIncomplete");

        // Only the verifier supplies these independent, typed observations.
        // Merely changing three flags on a batch must never allow closure.
        const auto& fresh = x.resultingProcess->identity;
        if (fresh.controllerSessionId != plan.expectedProcess.controllerSessionId ||
            fresh.generation <= plan.expectedProcess.generation || v->evidence.size() != 3) return deny;
        bool process = false, database = false, functional = false;
        for (const auto& e : v->evidence) {
            if (e.id.empty() || e.observedAt > event.observedAt ||
                std::count_if(v->evidence.begin(),v->evidence.end(),[&](const auto& z){return z.id==e.id;})!=1)
                return deny;
            if (const auto* p = std::get_if<ProcessObservation>(&e.observation)) {
                process = e.kind == EvidenceKind::Process && p->observedAt == e.observedAt &&
                    p->observedAt > x.finishedAt && same(p->identity, fresh) &&
                    p->state == ProcessState::Running && !p->controllerRequestedStop;
            } else if (const auto* d = std::get_if<DatabaseCheck>(&e.observation)) {
                if (e.kind != EvidenceKind::Database || d->checkedAt != e.observedAt ||
                    d->checkedAt > plan.createdAt || d->configuredDatabaseKey.empty() ||
                    !same(d->checkedGeneration, plan.expectedProcess) || !d->writersConfirmedStopped ||
                    d->integrity != CheckOutcome::Passed || d->foreignKeys != CheckOutcome::Passed) return deny;
                const auto latest = std::find_if(i.evidence.rbegin(), i.evidence.rend(),
                    [](const Evidence& z){return z.kind == EvidenceKind::Database;});
                if (latest == i.evidence.rend() ||
                    std::find(plan.evidenceRefs.begin(),plan.evidenceRefs.end(),latest->id) == plan.evidenceRefs.end())
                    return deny;
                const auto* prior = std::get_if<DatabaseCheck>(&latest->observation);
                database = prior && prior->configuredDatabaseKey == d->configuredDatabaseKey &&
                    prior->checkedAt == d->checkedAt && same(prior->checkedGeneration,d->checkedGeneration) &&
                    prior->integrity == d->integrity && prior->foreignKeys == d->foreignKeys &&
                    prior->writersConfirmedStopped && prior->sanitizedDetail == d->sanitizedDetail;
            } else if (const auto* h = std::get_if<HttpObservation>(&e.observation)) {
                if (e.kind != EvidenceKind::Http || h->observedAt != e.observedAt ||
                    h->observedAt <= x.finishedAt || !h->ownerSnapshot || !h->ownerSnapshot->expectedTarget ||
                    h->method != HttpMethod::Get || h->outcome != HttpOutcome::Completed ||
                    h->statusCode != 200u || h->captureUncertain || !h->requestOrdinal ||
                    (h->observedInterval && (h->observedInterval->count() < 0 ||
                     *h->observedInterval > std::chrono::milliseconds{2000}))) return deny;
                const auto& s = *h->ownerSnapshot;
                functional = s.attribution == Attribution::SnapshotCandidate && same(*s.expectedTarget, fresh) &&
                    s.queryStartedAt > x.finishedAt && s.queryStartedAt <= s.queryFinishedAt &&
                    s.queryFinishedAt <= event.observedAt && h->flow.serverAddress == "127.0.0.1" &&
                    h->flow.clientAddress == "127.0.0.1" && h->flow.clientPort && h->flow.serverPort &&
                    s.flow.clientPort == h->flow.clientPort && s.flow.serverPort == h->flow.serverPort &&
                    s.flow.clientAddress == h->flow.clientAddress && s.flow.serverAddress == h->flow.serverAddress;
            }
        }
        if (process && database && functional) return to(S::Recovered, "VerificationPassed");
        return deny;
    }
    return deny;
}
} // namespace rivive::p3_draft
