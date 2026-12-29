// Original 22 independent review probes plus regression and age boundaries.
#include "DiagnosisProposal.h"
#include "p3_draft.hpp"
#include <chrono>
#include <iostream>
using namespace rivive::p3_draft;
using namespace std::chrono_literals;

int main() {
    const PlanPolicy policy({"demo", "BookingBackend.exe", {}, "fixture", "rooms.db", 18090});
    const UtcTime t{1800000000000ms};
    const ProcessIdentity target{"s", 7, 3201, "created-7"};
    const FlowKey flow{"127.0.0.1", 50001, "127.0.0.1", 18090};
    const auto response = [&](const char* id, std::uint64_t ordinal, UtcTime at) {
        return Evidence{id, at, EvidenceKind::Http, HttpObservation{
            flow, ordinal, HttpMethod::Get, HttpOutcome::Completed, 503u, 25ms, at, false,
            ConnectionSnapshot{flow, at, at, target, Attribution::SnapshotCandidate}}};
    };
    const ProcessObservation running{target, ProcessState::Running, t + 100ms, {}, false};
    const Incident original{"incident", 4, IncidentStatus::Diagnosing, IncidentKind::HttpErrorResponse,
        t, {response("a", 1, t), {"running", running.observedAt, EvidenceKind::Process, running},
            response("b", 2, t + 200ms)}, {}, {}, {}};
    const RepairPlan stop{"stop", original.id, 1, ActionId::ForceStopOwnedTarget, target,
        {"running", "a", "b"}, t + 300ms, t + 1s, "Stop after repeated 5xx"};
    const Approval stopYes{"stop-yes", stop.id, 1, original.id, 5, ApprovalDecision::Approve,
        t + 400ms, "operator"};
    const ProcessObservation live{target, ProcessState::Running, t + 500ms, {}, false};
    const RuleAudit stopAudit{"RS25-P3-R2-v1", "RS25-R2", stop.evidenceRefs, stop.createdAt};
    const ProcessObservation stopped{target, ProcessState::Exited, t + 1s, 0u, true};
    const DatabaseCheck db{CheckOutcome::Passed, CheckOutcome::Passed, true,
        t + 1500ms, "read-only", target, "rooms.db"};
    auto history = original;
    history.plans.push_back(stop);
    history.approvals.push_back(stopYes);
    history.ruleAudits.push_back(stopAudit);
    history.revision = 9;
    history.status = IncidentStatus::NeedsReview;
    history.evidence.push_back({"stopped", stopped.observedAt, EvidenceKind::Process, stopped});
    history.evidence.push_back({"audit", db.checkedAt, EvidenceKind::Database, db});
    const RepairPlan start{"start", original.id, 2, ActionId::StartStoppedOwnedTarget,
        target, {"stopped", "audit"}, t + 2s, t + 4s, "Separate start after verified stop"};
    const Approval startYes{"start-yes", start.id, 2, original.id, 10, ApprovalDecision::Approve,
        t + 2500ms, "operator"};
    const ProcessObservation confirmed{target, ProcessState::Exited, t + 3s, 0u, true};
    const RuleAudit startAudit{"RS25-P3-R2-v1", {}, start.evidenceRefs, start.createdAt};

    int pass = 0, fail = 0;
    const auto expect = [&](const char* name, const char* stage, bool ok, bool expected) {
        if (ok == expected) ++pass; else ++fail;
        std::cout << (ok == expected ? "PASS " : "FAIL ") << name << " " << stage
                  << " expected=" << (expected ? "ACCEPT" : "REJECT")
                  << " actual=" << (ok ? "ACCEPT" : "REJECT") << '\n';
    };
    const auto check = [&](const char* name, const char* stage, const Status& s, bool expected) {
        expect(name, stage, std::holds_alternative<std::monostate>(s), expected);
    };
    const auto testStop = [&](const char* name, Incident i, bool expected) {
        check(name, "validate", policy.validate(stop, i, t + 600ms), expected);
        i.status = IncidentStatus::AwaitingApproval;
        ++i.revision;
        i.plans.push_back(stop);
        i.approvals.push_back(stopYes);
        i.ruleAudits.push_back(stopAudit);
        check(name, "revalidate", policy.revalidate(stop, stopYes, i, live, t + 600ms), expected);
    };
    const auto testStart = [&](const char* name, Incident i, bool expected) {
        check(name, "validate", policy.validate(start, i, t + 3s), expected);
        i.status = IncidentStatus::AwaitingApproval;
        ++i.revision;
        i.plans.push_back(start);
        i.approvals.push_back(startYes);
        i.ruleAudits.push_back(startAudit);
        check(name, "revalidate", policy.revalidate(start, startYes, i, confirmed, t + 3s), expected);
    };
    testStop("C1-normal-stop", original, true);
    testStart("C2-normal-start", history, true);
    auto badDb = history;
    std::get<DatabaseCheck>(badDb.evidence.back().observation).integrity = CheckOutcome::Inconclusive;
    testStart("C3-inconclusive-SQLite", badDb, false);
    auto duplicate = original;
    duplicate.evidence.back() = response("b", 1, t + 200ms);
    testStop("C4-duplicate-response", duplicate, false);

    auto gap = original;
    gap.detectedAt = t - 24h;
    gap.evidence[0] = response("a", 1, t - 24h);
    testStop("A1-503s-24h-apart", gap, false);
    auto oldOwner = original;
    auto& snapshot = *std::get<HttpObservation>(oldOwner.evidence[2].observation).ownerSnapshot;
    snapshot.queryStartedAt = snapshot.queryFinishedAt = t - 24h;
    testStop("A2-stale-attribution", oldOwner, false);

    auto mixed = history;
    ++std::get<ProcessObservation>(mixed.evidence[1].observation).identity.generation;
    testStart("B1-historical-process-generation-mismatch", mixed, false);
    auto ambiguous = history;
    ambiguous.plans.front().evidenceRefs = {"running", "a", "a"};
    testStart("B2-duplicate-historical-refs", ambiguous, false);
    auto uncertain = history;
    std::get<HttpObservation>(uncertain.evidence[0].observation).captureUncertain = true;
    testStart("B3-uncertain-historical-response", uncertain, false);
    auto late = history;
    late.evidence[2] = response("b", 2, stopYes.decidedAt + 1ms);
    testStart("B4-historical-response-after-stop-approval", late, false);

    auto wrongRev = history;
    wrongRev.approvals[0].incidentRevision = history.revision;
    testStart("D1-stop-approval-claims-review-revision", wrongRev, false);
    auto impossible = history;
    impossible.approvals.front().incidentRevision = 8;
    testStart("prior-approval-after-claim", impossible, false);
    auto brokenAudit = history;
    brokenAudit.ruleAudits.front().evidenceRefs.back() = "missing";
    testStart("prior-audit-wrong-ref", brokenAudit, false);
    brokenAudit = history;
    brokenAudit.ruleAudits.front().matchedRuleId = "RS25-R1";
    testStart("prior-audit-wrong-rule", brokenAudit, false);
    auto extended = stop;
    extended.expiresAt = t + 30s;
    auto waiting = original;
    waiting.status = IncidentStatus::AwaitingApproval;
    ++waiting.revision;
    waiting.plans = {extended};
    waiting.ruleAudits = {stopAudit};
    const std::vector<EvidenceId> attributed{"a", "b"};
    const auto validate = [&](const RepairPlan& plan, const Incident& i, UtcTime at) {
        return policy.validate(plan, i, at);
    };
    for (const auto age : {4999ms, 5000ms, 5001ms}) {
        const auto now = t + age;
        const bool fresh = age <= 5s;
        auto sample = live;
        sample.observedAt = now;
        check("age", "proposal", policy.validate(extended, original, now), fresh);
        check("age", "pre-claim", policy.revalidate(extended, stopYes, waiting, sample, now), fresh);
        auto stored = waiting;
        stored.approvals.push_back(stopYes);
        check("age", "after-prepare", policy.revalidate(extended, stopYes, stored, sample, now), fresh);
        const auto proposal = rivive::rs25::buildProposal(
            {original, target, 18090, "rooms.db", now - 5s, now, attributed, false, 2},
            "candidate", 1, t + 30s, validate);
        const auto* diagnosis = std::get_if<DiagnosisResult>(&proposal);
        expect("RS25-window", "proposal", diagnosis && diagnosis->proposedPlan.has_value() == fresh, true);
    }
    auto ancient = original;
    auto& owner = *std::get<HttpObservation>(ancient.evidence.back().observation).ownerSnapshot;
    owner.queryStartedAt = t - 4400ms;
    testStop("owner-query-inclusive", ancient, true);
    owner.queryStartedAt -= 1ms;
    testStop("owner-query-straddles-boundary", ancient, false);
    owner.queryStartedAt = UtcTime::min();
    testStop("extreme-past", ancient, false);
    auto oldProcess = original;
    auto& observation = oldProcess.evidence[1];
    observation.observedAt = std::get<ProcessObservation>(observation.observation).observedAt = t - 4401ms;
    testStop("old-process", oldProcess, false);
    auto restart = start;
    restart.expiresAt = t + 30s;
    auto pending = history;
    pending.status = IncidentStatus::AwaitingApproval;
    ++pending.revision;
    pending.plans.push_back(restart);
    pending.ruleAudits.push_back(startAudit);
    check("stop-history-checked-at-approval", "proposal", policy.validate(restart, history, t + 6s), true);
    check("current-confirmation-too-old", "proposal", policy.validate(restart, history, t + 6001ms), false);
    check("stop-history-checked-at-approval", "pre-claim",
          policy.revalidate(restart, startYes, pending, confirmed, t + 6s), true);
    check("current-confirmation-too-old", "pre-claim",
          policy.revalidate(restart, startYes, pending, confirmed, t + 6001ms), false);

    // P3 carries overflow as an outcome, not a byte count. Model the producer
    // at the measured response boundary, including the headers. No live parser.
    const std::string header = "HTTP/1.1 503 Unavailable\r\nConnection: close\r\n\r\n";
    for (const auto bytes : {40959u, 40960u, 40961u}) {
        const auto responseStream = header + std::string(bytes - header.size(), 'x');
        const bool exceeded = responseStream.size() > 40960u;
        const auto result = rivive::rs25::buildProposal(
            {original, target, 18090, "rooms.db", t - 4s, t + 600ms, attributed, exceeded, 2},
            "size", 1, t + 2s, validate);
        const auto* diagnosis = std::get_if<DiagnosisResult>(&result);
        expect("RS25-size", "proposal", diagnosis && diagnosis->proposedPlan.has_value() == (bytes <= 40960u), true);
        auto sizeCase = original;
        auto& http = std::get<HttpObservation>(sizeCase.evidence.front().observation);
        http.outcome = exceeded ? HttpOutcome::ObservationLimitExceeded : HttpOutcome::Completed;
        http.observedInterval = 2s;
        testStop("response-limit", sizeCase, bytes <= 40960u);
    }
    // A missing previous audit in an otherwise audited start cannot mask a broken chain.
    auto missingPrior = pending;
    missingPrior.ruleAudits.erase(missingPrior.ruleAudits.begin());
    check("prior-audit-missing", "pre-claim",
          policy.revalidate(restart, startYes, missingPrior, confirmed, t + 3s), false);
    auto delayed = original;
    std::get<HttpObservation>(delayed.evidence.front().observation).observedInterval = 2s + 1us;
    testStop("one-microsecond-over", delayed, false);
    std::cout << "Review: " << pass << " passed, " << fail << " failed\n";
    return fail == 0 ? 0 : 1;
}
