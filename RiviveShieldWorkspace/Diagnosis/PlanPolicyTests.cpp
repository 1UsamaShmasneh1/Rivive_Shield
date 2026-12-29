#include "p3_draft.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <type_traits>

using namespace rivive::p3_draft;
using namespace std::chrono_literals;

int main() {
    static_assert(!std::is_copy_constructible_v<PlanPolicy>);
    static_assert(!std::is_copy_assignable_v<PlanPolicy>);

    unsigned positive = 0, negative = 0, failures = 0;
    const auto check = [&](const char* name, const Status& result, bool accept) {
        const auto* error = std::get_if<Error>(&result);
        if (accept ? std::holds_alternative<std::monostate>(result)
                   : error && !error->sanitizedMessage.empty()) {
            ++(accept ? positive : negative);
        } else {
            ++failures;
            std::cerr << "FAIL " << name << (error ? ": " + error->sanitizedMessage : "") << '\n';
        }
    };

    // All values are synthetic. No process, connection or database is opened.
    const UtcTime t{100000ms};
    auto clock = t + 600ms;
    const Now now = [&] { return clock; };
    const TargetConfiguration cfg{"fixture", "BookingBackend.exe", {}, "fixture", "rooms.db", 18090};
    const PlanPolicy policy(cfg);
    const ProcessIdentity owner{"session", 7, 3201, "created-7"};
    const FlowKey flow{"127.0.0.1", 50001, "127.0.0.1", cfg.loopbackPort};
    const auto http = [&](const char* id, std::uint64_t ordinal, UtcTime at) {
        return Evidence{id, at, EvidenceKind::Http, HttpObservation{
            flow, ordinal, HttpMethod::Get, HttpOutcome::Completed, 503u, 25ms, at, false,
            ConnectionSnapshot{flow, at, at, owner, Attribution::SnapshotCandidate}}};
    };
    const auto awaiting = [](Incident incident, const RepairPlan& plan) {
        incident.status = IncidentStatus::AwaitingApproval;
        ++incident.revision;
        incident.plans.push_back(plan);
        return incident;
    };

    // RS25-P01. An unexpected exit is independent of the requested stop path.
    const ProcessObservation exited{owner, ProcessState::Exited, t, 1u, false};
    const Incident unexpected{"exit", 2, IncidentStatus::Diagnosing, IncidentKind::ProcessExited,
        t, {{"exit-proof", t, EvidenceKind::Process, exited}}, {}, {}, {}};
    const RepairPlan restart{"restart", unexpected.id, 1, ActionId::StartStoppedOwnedTarget,
        owner, {"exit-proof"}, t + 100ms, t + 1s, "Start after unexpected exit"};
    const auto exitPending = awaiting(unexpected, restart);
    const Approval restartYes{"yes-exit", restart.id, restart.revision, unexpected.id,
        exitPending.revision, ApprovalDecision::Approve, t + 300ms, "operator"};
    const ProcessObservation stillExited{owner, ProcessState::Exited, now(), 1u, false};
    check("P01 proposal", policy.validate(restart, unexpected, now()), true);
    check("P01 approval", policy.revalidate(restart, restartYes, exitPending, stillExited, now()), true);
    auto badExit = unexpected;
    std::get<ProcessObservation>(badExit.evidence.front().observation).controllerRequestedStop = true;
    check("requested exit is not P01", policy.validate(restart, badExit, now()), false);
    auto contradictory = unexpected;
    contradictory.evidence.push_back(http("healthy", 1, t));
    std::get<HttpObservation>(contradictory.evidence.back().observation).statusCode = 200u;
    check("N05 contradictory exit", policy.validate(restart, contradictory, now()), false);

    // RS25-P02. The two requests share a connection but have distinct ordinals.
    const ProcessObservation running{owner, ProcessState::Running, t + 100ms, {}, false};
    const Incident fault{"incident", 4, IncidentStatus::Diagnosing, IncidentKind::HttpErrorResponse, t,
        {http("a", 1, t), {"running", running.observedAt, EvidenceKind::Process, running},
         http("b", 2, t + 200ms)}, {}, {}, {}};
    const RepairPlan stop{"stop", fault.id, 1, ActionId::ForceStopOwnedTarget, owner,
        {"running", "a", "b"}, t + 300ms, t + 1s, "Stop after repeated 5xx"};
    const auto pending = awaiting(fault, stop);
    const Approval yes{"yes-stop", stop.id, stop.revision, fault.id, pending.revision,
        ApprovalDecision::Approve, t + 400ms, "operator"};
    const ProcessObservation live{owner, ProcessState::Running, t + 500ms, {}, false};
    check("P02 proposal", policy.validate(stop, fault, now()), true);
    check("P02 approval", policy.revalidate(stop, yes, pending, live, now()), true);
    auto prepared = pending;
    prepared.approvals.push_back(yes);
    check("same prepared decision", policy.revalidate(stop, yes, prepared, live, now()), true);
    check("proposal cannot approve", policy.revalidate(stop, yes, fault, live, now()), false);
    check("cannot propose while awaiting", policy.validate(stop, pending, now()), false);
    clock = stop.expiresAt - 1ms;
    check("just before expiry", policy.revalidate(stop, yes, pending, live, now()), true);
    clock += 1ms;
    check("expiry is exclusive", policy.revalidate(stop, yes, pending, live, now()), false);
    check("expired proposal", policy.validate(stop, fault, now()), false);
    clock = t + 600ms;

    auto audited = prepared;
    audited.ruleAudits.push_back({"RS25-P3-R2-v1", "RS25-R2", stop.evidenceRefs, stop.createdAt});
    check("current diagnosis", policy.revalidate(stop, yes, audited, live, now()), true);
    auto oldAudit = audited;
    oldAudit.ruleAudits.back().evaluatedAt = t;
    check("audit predates evidence", policy.revalidate(stop, yes, oldAudit, live, now()), false);
    oldAudit = audited;
    oldAudit.ruleAudits.back().evidenceRefs.pop_back();
    check("audit refs differ", policy.revalidate(stop, yes, oldAudit, live, now()), false);
    oldAudit = audited;
    oldAudit.ruleAudits.back().matchedRuleId = "RS25-R1";
    check("wrong diagnosis", policy.revalidate(stop, yes, oldAudit, live, now()), false);
    for (const auto state : {IncidentStatus::Detected, IncidentStatus::Diagnosing, IncidentStatus::Executing,
                             IncidentStatus::Verifying, IncidentStatus::Recovered, IncidentStatus::NeedsReview,
                             IncidentStatus::Declined, IncidentStatus::Unresolved}) {
        auto wrongPhase = prepared;
        wrongPhase.status = state;
        check("pre-claim phase", policy.revalidate(stop, yes, wrongPhase, live, now()), false);
    }

    const auto rejectDecision = [&](const char* name, const auto& change) {
        auto decision = yes;
        change(decision);
        check(name, policy.revalidate(stop, decision, pending, live, now()), false);
    };
    rejectDecision("no approval ID", [](auto& a) { a.id.clear(); });
    rejectDecision("explicit rejection", [](auto& a) { a.decision = ApprovalDecision::Reject; });
    rejectDecision("other incident", [](auto& a) { a.incidentId = "other"; });
    rejectDecision("old incident revision", [](auto& a) { --a.incidentRevision; });
    rejectDecision("other plan", [](auto& a) { a.planId = "other"; });
    rejectDecision("old plan revision", [](auto& a) { --a.planRevision; });
    rejectDecision("predates proposal", [&](auto& a) { a.decidedAt = stop.createdAt - 1ms; });
    rejectDecision("future approval", [&](auto& a) { a.decidedAt = now() + 1ms; });
    auto inconsistent = prepared;
    inconsistent.approvals.back().operatorLabel = "someone else";
    check("changed stored approval", policy.revalidate(stop, yes, inconsistent, live, now()), false);
    inconsistent = prepared;
    inconsistent.approvals.push_back(yes);
    check("ambiguous approval ID", policy.revalidate(stop, yes, inconsistent, live, now()), false);
    inconsistent = prepared;
    inconsistent.approvals.back().decision = ApprovalDecision::Reject;
    inconsistent.approvals.back().id = "declined";
    check("decision superseded", policy.revalidate(stop, yes, inconsistent, live, now()), false);

    const auto rejectPlan = [&](const char* name, const auto& change) {
        auto supplied = stop;
        change(supplied);
        check(name, policy.revalidate(supplied, yes, pending, live, now()), false);
    };
    rejectPlan("reworded", [](auto& p) { p.explanation += "!"; });
    rejectPlan("extended", [](auto& p) { p.expiresAt += 1ms; });
    rejectPlan("creation changed", [](auto& p) { p.createdAt += 1ms; });
    rejectPlan("evidence reordered", [](auto& p) { std::swap(p.evidenceRefs[1], p.evidenceRefs[2]); });
    rejectPlan("retargeted", [](auto& p) { ++p.expectedProcess.processId; });
    rejectPlan("action changed", [](auto& p) { p.action = ActionId::StartStoppedOwnedTarget; });
    rejectPlan("changed incident", [](auto& p) { p.incidentId = "other"; });
    rejectPlan("changed plan ID", [](auto& p) { p.id = "other"; });
    rejectPlan("changed revision", [](auto& p) { ++p.revision; });
    auto other = pending;
    other.plans.clear();
    check("plan missing", policy.revalidate(stop, yes, other, live, now()), false);
    other = pending;
    other.plans.push_back(stop);
    check("duplicate plan", policy.revalidate(stop, yes, other, live, now()), false);
    other.plans.back().id = "later";
    ++other.plans.back().revision;
    check("plan superseded", policy.revalidate(stop, yes, other, live, now()), false);
    other = pending;
    other.status = IncidentStatus::Executing;
    check("already executing", policy.revalidate(stop, yes, other, live, now()), false);

    const auto rejectLive = [&](const char* name, const auto& change) {
        auto current = live;
        change(current);
        check(name, policy.revalidate(stop, yes, pending, current, now()), false);
    };
    rejectLive("reused PID", [](auto& o) { o.identity.creationToken = "other"; });
    rejectLive("other session", [](auto& o) { o.identity.controllerSessionId = "other"; });
    rejectLive("other generation", [](auto& o) { ++o.identity.generation; });
    rejectLive("other PID", [](auto& o) { ++o.identity.processId; });
    rejectLive("unknown target", [](auto& o) { o.state = ProcessState::Unknown; });
    rejectLive("already stopped", [](auto& o) { o.state = ProcessState::Exited; });
    rejectLive("stop pending", [](auto& o) { o.controllerRequestedStop = true; });
    rejectLive("pre-approval sample", [&](auto& o) { o.observedAt = yes.decidedAt - 1ms; });
    rejectLive("future sample", [&](auto& o) { o.observedAt = now() + 1ms; });

    // The same proof must survive proposal and pre-claim validation.
    const auto rejectEvidence = [&](const char* name, const auto& change) {
        auto sample = fault;
        auto proposal = stop;
        change(sample, proposal);
        check(name, policy.validate(proposal, sample, now()), false);
        check(name, policy.revalidate(proposal, yes, awaiting(sample, proposal), live, now()), false);
    };
    rejectEvidence("unversioned plan", [](auto&, auto& p) { p.revision = 0; });
    rejectEvidence("unversioned incident", [](auto& i, auto&) { i.revision = 0; });
    rejectEvidence("future proposal", [&](auto&, auto& p) { p.createdAt = now() + 1ms; });
    rejectEvidence("unbound proposal", [](auto&, auto& p) { p.incidentId.clear(); });
    rejectEvidence("unsupported action", [](auto&, auto& p) { p.action = static_cast<ActionId>(42); });
    rejectEvidence("PID without authority", [](auto&, auto& p) { p.expectedProcess.creationToken.clear(); });
    rejectEvidence("N08 unknown fault", [](auto& i, auto&) { i.kind = IncidentKind::Unknown; });
    rejectEvidence("N06 no DB repair", [](auto& i, auto&) { i.kind = IncidentKind::DatabaseCheckFailed; });
    rejectEvidence("N03 limited", [](auto& i, auto&) { i.kind = IncidentKind::ObservationLimitExceeded; });
    rejectEvidence("N04 no evidence", [](auto& i, auto&) { i.evidence.clear(); });
    rejectEvidence("empty references", [](auto&, auto& p) { p.evidenceRefs.clear(); });
    rejectEvidence("missing reference", [](auto&, auto& p) { p.evidenceRefs.back() = "absent"; });
    rejectEvidence("reused reference", [](auto&, auto& p) { p.evidenceRefs.back() = "a"; });
    rejectEvidence("duplicate evidence ID", [](auto& i, auto&) { i.evidence.back().id = "a"; });
    rejectEvidence("type mismatch", [](auto& i, auto&) { i.evidence.front().kind = EvidenceKind::Process; });
    rejectEvidence("N02 HTTP only", [](auto& i, auto& p) {
        i.evidence.erase(i.evidence.begin() + 1);
        p.evidenceRefs.erase(p.evidenceRefs.begin());
    });
    rejectEvidence("N09 single 503", [](auto& i, auto& p) {
        i.evidence.pop_back();
        p.evidenceRefs.pop_back();
    });
    rejectEvidence("process generation", [](auto& i, auto&) {
        ++std::get<ProcessObservation>(i.evidence[1].observation).identity.generation;
    });
    rejectEvidence("superseded process", [&](auto& i, auto&) {
        auto newer = running;
        newer.observedAt += 1ms;
        i.evidence.push_back({"newer", newer.observedAt, EvidenceKind::Process, newer});
    });
    rejectEvidence("newer uncertainty", [&](auto& i, auto&) {
        i.evidence.push_back({"loss", t + 500ms, EvidenceKind::Failure, Error{ErrorCode::LimitExceeded, {}}});
    });
    rejectEvidence("unreferenced healthy response", [&](auto& i, auto&) {
        i.evidence.push_back(http("later", 3, t + 250ms));
        std::get<HttpObservation>(i.evidence.back().observation).statusCode = 200u;
    });
    const auto rejectHttp = [&](const char* name, const auto& change) {
        rejectEvidence(name, [&](auto& i, auto&) {
            change(std::get<HttpObservation>(i.evidence.back().observation));
        });
    };
    rejectHttp("N01 healthy", [](auto& h) { h.statusCode = 200u; });
    rejectHttp("N02 unknown", [](auto& h) { h.ownerSnapshot->attribution = Attribution::Unknown; });
    rejectHttp("N03 over limit", [](auto& h) { h.outcome = HttpOutcome::ObservationLimitExceeded; });
    rejectHttp("N04 incomplete", [](auto& h) { h.outcome = HttpOutcome::Incomplete; });
    rejectHttp("N09 copied request", [](auto& h) { h.requestOrdinal = 1; });
    rejectHttp("missing status", [](auto& h) { h.statusCode.reset(); });
    rejectHttp("negative interval", [](auto& h) { h.observedInterval = -1us; });
    rejectHttp("reversed snapshot", [](auto& h) { h.ownerSnapshot->queryStartedAt += 1ms; });
    rejectHttp("unsupported method", [](auto& h) { h.method = HttpMethod::Unsupported; });
    rejectHttp("uncertain capture", [](auto& h) { h.captureUncertain = true; });
    rejectHttp("wrong generation", [](auto& h) { ++h.ownerSnapshot->expectedTarget->generation; });
    rejectHttp("missing snapshot", [](auto& h) { h.ownerSnapshot.reset(); });
    rejectHttp("changed flow", [](auto& h) { ++h.ownerSnapshot->flow.clientPort; });
    rejectHttp("wrong port", [](auto& h) { ++h.flow.serverPort; h.ownerSnapshot->flow = h.flow; });
    rejectHttp("snapshot in future", [&](auto& h) { h.ownerSnapshot->queryFinishedAt = now() + 1ms; });
    rejectHttp("inconsistent timestamps", [](auto& h) { h.observedAt += 1ms; });
    rejectHttp("over 2000ms", [](auto& h) { h.observedInterval = 2000ms + 1us; });
    auto boundary = fault;
    std::get<HttpObservation>(boundary.evidence.back().observation).observedInterval = 2000ms;
    check("2000ms inclusive", policy.validate(stop, boundary, now()), true);

    // RS25-P03. Only the history supplied by the incident owner is visible here.
    clock = t + 3s;
    const ProcessObservation stopped{owner, ProcessState::Exited, t + 1s, 0u, true};
    const DatabaseCheck audit{CheckOutcome::Passed, CheckOutcome::Passed, true,
        t + 1500ms, "read-only", owner, cfg.bookingDatabasePath};
    auto reviewed = prepared;
    reviewed.status = IncidentStatus::NeedsReview;
    reviewed.revision = 9;
    reviewed.evidence.push_back({"stopped", stopped.observedAt, EvidenceKind::Process, stopped});
    reviewed.evidence.push_back({"audit", audit.checkedAt, EvidenceKind::Database, audit});
    const RepairPlan start{"start", fault.id, 2, ActionId::StartStoppedOwnedTarget, owner,
        {"stopped", "audit"}, t + 2s, t + 4s, "Start after confirmed stop and DB verification"};
    const auto startPending = awaiting(reviewed, start);
    const Approval fresh{"yes-start", start.id, start.revision, fault.id, startPending.revision,
        ApprovalDecision::Approve, t + 2500ms, "operator"};
    const ProcessObservation confirmed{owner, ProcessState::Exited, now(), 0u, true};
    check("P03 start proposal", policy.validate(start, reviewed, now()), true);
    check("P03 fresh decision", policy.revalidate(start, fresh, startPending, confirmed, now()), true);
    check("stop approval cannot start", policy.revalidate(start, yes, startPending, confirmed, now()), false);
    auto preparedStart = startPending;
    preparedStart.approvals.push_back(fresh);
    preparedStart.ruleAudits = audited.ruleAudits;
    preparedStart.ruleAudits.push_back({"RS25-P3-R2-v1", {}, start.evidenceRefs, start.createdAt});
    check("P03 stored decision", policy.revalidate(start, fresh, preparedStart, confirmed, now()), true);
    auto sameTick = reviewed;
    auto& dbEvent = sameTick.evidence.back();
    dbEvent.observedAt = stopped.observedAt;
    std::get<DatabaseCheck>(dbEvent.observation).checkedAt = stopped.observedAt;
    check("append order resolves millisecond tie", policy.validate(start, sameTick, now()), true);
    std::iter_swap(sameTick.evidence.end() - 2, sameTick.evidence.end() - 1);
    check("same tick reversed", policy.validate(start, sameTick, now()), false);
    auto reused = fresh;
    reused.id = yes.id;
    check("renamed decision", policy.revalidate(start, reused, startPending, confirmed, now()), false);
    auto uncertainStop = confirmed;
    uncertainStop.controllerRequestedStop = false;
    check("lost stop proof", policy.revalidate(start, fresh, startPending, uncertainStop, now()), false);

    const auto rejectStart = [&](const char* name, const auto& change) {
        auto history = reviewed;
        change(history);
        check(name, policy.validate(start, history, now()), false);
        check(name, policy.revalidate(start, fresh, awaiting(history, start), confirmed, now()), false);
    };
    // Review 18 Dec: a new start decision must not rehabilitate a stop approval
    // bound to the revision at which StartPlanReady is being proposed (D1).
    const auto rejectPreparedStart = [&](const char* name, const auto& change) {
        auto history = preparedStart;
        change(history);
        check(name, policy.revalidate(start, fresh, history, confirmed, now()), false);
    };
    rejectPreparedStart("D1 prepared start with inconsistent stop revision", [&](auto& i) {
        i.approvals.front().incidentRevision = reviewed.revision;
    });
    rejectStart("D1 stop approval bound to start proposal revision", [](auto& i) {
        i.approvals.back().incidentRevision = i.revision;
    });
    // B1-B4: retain the original stop proof, even with valid post-stop evidence
    // and a separate current start approval.
    rejectStart("B1 historical process generation", [](auto& i) {
        ++std::get<ProcessObservation>(i.evidence[1].observation).identity.generation;
    });
    rejectStart("B2 duplicate historical reference", [](auto& i) {
        i.plans.back().evidenceRefs.back() = i.plans.back().evidenceRefs[1];
    });
    rejectStart("B3 historical capture uncertain", [](auto& i) {
        std::get<HttpObservation>(i.evidence[2].observation).captureUncertain = true;
    });
    rejectStart("B4 historical response after stop approval", [&](auto& i) {
        auto& e = i.evidence[2];
        e.observedAt = yes.decidedAt + 1ms;
        std::get<HttpObservation>(e.observation).observedAt = e.observedAt;
    });
    rejectStart("historical ownership snapshot has wrong generation", [](auto& i) {
        ++std::get<HttpObservation>(i.evidence[2].observation).ownerSnapshot->expectedTarget->generation;
    });
    rejectStart("historical response after proposal but before stop approval", [&](auto& i) {
        auto& e = i.evidence[2];
        e.observedAt = stop.createdAt + 1ms;
        std::get<HttpObservation>(e.observation).observedAt = e.observedAt;
    });
    rejectStart("historical ownership snapshot captured after stop proposal", [&](auto& i) {
        std::get<HttpObservation>(i.evidence[2].observation).ownerSnapshot->queryFinishedAt =
            stop.createdAt + 1ms;
    });
    rejectPreparedStart("B1 prepared start with wrong historical generation", [](auto& i) {
        ++std::get<ProcessObservation>(i.evidence[1].observation).identity.generation;
    });
    rejectPreparedStart("B2 prepared start with duplicate historical reference", [](auto& i) {
        i.plans.front().evidenceRefs.back() = i.plans.front().evidenceRefs[1];
    });
    rejectPreparedStart("B3 prepared start with uncertain historical capture", [](auto& i) {
        std::get<HttpObservation>(i.evidence[2].observation).captureUncertain = true;
    });
    rejectPreparedStart("B4 prepared start with late historical response", [&](auto& i) {
        auto& e = i.evidence[2];
        e.observedAt = yes.decidedAt + 1ms;
        std::get<HttpObservation>(e.observation).observedAt = e.observedAt;
    });
    rejectStart("ambiguous stop", [&](auto& i) { i.plans.push_back(stop); });
    rejectStart("ambiguous stop approval", [&](auto& i) { i.approvals.push_back(yes); });
    rejectStart("unknown origin", [](auto& i) { i.kind = IncidentKind::Unknown; });
    rejectStart("missing prior proof", [](auto& i) { i.evidence.erase(i.evidence.begin()); });
    rejectStart("reused stop revision", [&](auto& i) { i.plans.back().revision = start.revision; });
    rejectStart("stop evidence now cites audit", [](auto& i) { i.plans.back().evidenceRefs = {"audit"}; });
    rejectStart("no stop plan", [](auto& i) { i.plans.clear(); });
    rejectStart("no stop approval", [](auto& i) { i.approvals.clear(); });
    rejectStart("stop rejected", [](auto& i) { i.approvals.back().decision = ApprovalDecision::Reject; });
    rejectStart("stop approval expired", [](auto& i) { i.approvals.back().decidedAt = i.plans.back().expiresAt; });
    rejectStart("stop identity changed", [](auto& i) { ++i.plans.back().expectedProcess.generation; });
    rejectStart("no confirmed stop", [](auto& i) { i.evidence.erase(i.evidence.end() - 2); });
    rejectStart("unconfirmed stop", [](auto& i) {
        std::get<ProcessObservation>(i.evidence[i.evidence.size() - 2].observation).controllerRequestedStop = false;
    });
    rejectStart("stop of different target", [](auto& i) {
        ++std::get<ProcessObservation>(i.evidence[i.evidence.size() - 2].observation).identity.processId;
    });
    rejectStart("N07 audit missing", [](auto& i) { i.evidence.pop_back(); });
    rejectStart("N07 audit before stop", [](auto& i) { std::iter_swap(i.evidence.end() - 2, i.evidence.end() - 1); });
    rejectStart("N07 superseded audit", [&](auto& i) {
        auto later = audit;
        later.integrity = CheckOutcome::Failed;
        i.evidence.push_back({"later", later.checkedAt, EvidenceKind::Database, later});
    });
    rejectStart("reopened process", [&](auto& i) {
        i.evidence.push_back({"live", now(), EvidenceKind::Process,
                              ProcessObservation{owner, ProcessState::Running, now(), {}, false}});
    });
    const auto rejectDb = [&](const char* name, const auto& change) {
        rejectStart(name, [&](auto& i) {
            auto& e = i.evidence.back();
            auto& db = std::get<DatabaseCheck>(e.observation);
            change(db);
            e.observedAt = db.checkedAt;
        });
    };
    for (const auto outcome : {CheckOutcome::Failed, CheckOutcome::Inconclusive, CheckOutcome::NotRun}) {
        rejectDb("N07 integrity", [&](auto& db) { db.integrity = outcome; });
        rejectDb("N07 foreign keys", [&](auto& db) { db.foreignKeys = outcome; });
    }
    rejectDb("writers not stopped", [](auto& db) { db.writersConfirmedStopped = false; });
    rejectDb("other DB", [](auto& db) { db.configuredDatabaseKey = "other.db"; });
    rejectDb("other lifetime", [](auto& db) { db.checkedGeneration.creationToken = "other"; });
    rejectDb("pre-stop check", [&](auto& db) { db.checkedAt = stopped.observedAt - 1ms; });
    rejectDb("post-proposal check", [&](auto& db) { db.checkedAt = start.createdAt + 1ms; });

    // Reuse the exact original inputs after rejection. No operation consumes approval.
    check("stop rejection leaves incident pending",
          policy.revalidate(start, yes, preparedStart, confirmed, now()), false);
    check("prepared approval and history remain valid",
          policy.revalidate(start, fresh, preparedStart, confirmed, now()), true);
    check("rejection preserves valid inputs", policy.revalidate(start, fresh, startPending, confirmed, now()), true);
    std::cout << "RS-13: " << positive << " accepted, " << negative << " rejected, "
              << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
