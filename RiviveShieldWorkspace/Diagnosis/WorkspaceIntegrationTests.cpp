#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "OwnedDiagnosisBridge.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace rivive::p3_draft;
using namespace rivive::rs25;

std::string ownTestExecutable() {
    std::vector<wchar_t> buffer(32768);
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return {};
    return std::filesystem::path(std::wstring(buffer.data(), length)).u8string();
}

std::string resolveTempDir() {
    std::error_code ec;
    auto p = std::filesystem::temp_directory_path(ec);
    if (ec) return {};
    return p.u8string();
}

UtcTime utcNowMs() {
    return std::chrono::time_point_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now());
}

class ControlledLoopbackObserver final : public ConnectionObserver {
public:
    explicit ControlledLoopbackObserver(std::optional<ErrorCode> failWith = std::nullopt)
        : failWith_(failWith) {}

    Result<ConnectionSnapshot> snapshot(
        const FlowKey& flow, const ProcessIdentity& expectedOwner) const override {
        if (failWith_.has_value()) {
            return Error{*failWith_, "Simulated live re-verification failure"};
        }
        const UtcTime t = utcNowMs();
        return ConnectionSnapshot{flow, t, t, expectedOwner, Attribution::SnapshotCandidate};
    }

private:
    std::optional<ErrorCode> failWith_;
};
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--owned-test-worker") {
        std::this_thread::sleep_for(std::chrono::seconds{15});
        return 0;
    }
    if (argc != 1) return 2;
    unsigned passed = 0, failed = 0;
    const auto check = [&](const char* name, bool ok) {
        if (ok) ++passed;
        else { ++failed; std::cerr << "[FAIL] " << name << "\n"; }
    };

    const std::string testPath = ownTestExecutable();
    const std::string tempDir = resolveTempDir();
    TargetConfiguration cfg{"workspace-demo", testPath, {"--owned-test-worker"}, tempDir, "bookings-db", 18090};

    PlanPolicy realPolicy(cfg);

    WindowsOwnedDemoProcess processOwner(cfg, "sess-ws-int");
    auto started = processOwner.start(SteadyTime::clock::now() + std::chrono::seconds(5));
    const auto* ownerId = std::get_if<ProcessIdentity>(&started);
    check("workspace owned process started", ownerId != nullptr);

    if (ownerId != nullptr) {
        const UtcTime now = utcNowMs();
        const FlowKey flow{"127.0.0.1", 52100, "127.0.0.1", 18090};
        const ConnectionSnapshot candidate{flow, now - std::chrono::seconds(2), now - std::chrono::seconds(1), *ownerId, Attribution::SnapshotCandidate};
        const Incident incident{
            "inc-ws-1", 1, IncidentStatus::Diagnosing, IncidentKind::HttpErrorResponse, now,
            {
                Evidence{"ev-proc-1", now, EvidenceKind::Process, ProcessObservation{*ownerId, ProcessState::Running, now, std::nullopt, false}}, Evidence{"ev-1", now - std::chrono::seconds(1), EvidenceKind::Http,
                         HttpObservation{flow, 1, HttpMethod::Get, HttpOutcome::Completed, 500, std::nullopt, now - std::chrono::seconds(1), false, candidate}},
                Evidence{"ev-2", now, EvidenceKind::Http,
                         HttpObservation{flow, 2, HttpMethod::Post, HttpOutcome::Completed, 502, std::nullopt, now, false, candidate}}
            },
            {}, {}, {}
        };

        ControlledLoopbackObserver internalErrObs(ErrorCode::InternalError);
        OwnedDiagnosisBridge internalErrBridge(processOwner, internalErrObs, realPolicy);
        auto resInternal = internalErrBridge.diagnoseAndPropose(
            incident, 18090, "bookings-db", now - std::chrono::seconds(5), now, false, 2,
            "ws-plan-err1", 1, now + std::chrono::minutes(5));
        check("integration: InternalError blocks stop plan",
              std::holds_alternative<DiagnosisResult>(resInternal) &&
              !std::get<DiagnosisResult>(resInternal).proposedPlan.has_value());

        ControlledLoopbackObserver limitErrObs(ErrorCode::LimitExceeded);
        OwnedDiagnosisBridge limitErrBridge(processOwner, limitErrObs, realPolicy);
        auto resLimit = limitErrBridge.diagnoseAndPropose(
            incident, 18090, "bookings-db", now - std::chrono::seconds(5), now, false, 2,
            "ws-plan-err2", 1, now + std::chrono::minutes(5));
        check("integration: LimitExceeded blocks stop plan",
              std::holds_alternative<DiagnosisResult>(resLimit) &&
              !std::get<DiagnosisResult>(resLimit).proposedPlan.has_value());

        ControlledLoopbackObserver healthyObs;
        OwnedDiagnosisBridge healthyBridge(processOwner, healthyObs, realPolicy);
        auto resHealthy = healthyBridge.diagnoseAndPropose(
            incident, 18090, "bookings-db", now - std::chrono::seconds(5), now, false, 2,
            "ws-plan-ok", 1, now + std::chrono::minutes(5));
        const auto* diagOk = std::get_if<DiagnosisResult>(&resHealthy);
        check("integration: healthy path proposes ForceStopOwnedTarget",
              diagOk != nullptr && diagOk->proposedPlan.has_value() &&
              diagOk->proposedPlan->action == ActionId::ForceStopOwnedTarget);

        if (diagOk && diagOk->proposedPlan.has_value()) {
            const auto& plan = *diagOk->proposedPlan;
            auto awaiting = incident;
            awaiting.status = IncidentStatus::AwaitingApproval;
            ++awaiting.revision;
            awaiting.plans.push_back(plan);
            const Approval approval{"app-1", plan.id, plan.revision, awaiting.id,
                                    awaiting.revision, ApprovalDecision::Approve, now, "admin"};
            const auto liveObs = processOwner.observe();
            const auto* po = std::get_if<ProcessObservation>(&liveObs);
            check("running process observation available for pre-claim tests", po != nullptr);
            if (po) {
                // Use a time sampled after the independent process observation.
                const auto checkedAt = utcNowMs();
                const auto run = [&](const RepairPlan& p, const Approval& a, const Incident& i,
                                     const ProcessObservation& o, UtcTime t) {
                    return realPolicy.revalidate(p, a, i, o, t);
                };
                const auto rejects = [&](const char* name, const Status& result, ErrorCode expected) {
                    const auto* err = std::get_if<Error>(&result);
                    check(name, err && err->code == expected);
                };
                check("AwaitingApproval accepts exact approval before claim",
                      std::holds_alternative<std::monostate>(run(plan, approval, awaiting, *po, checkedAt)));
                auto displaced = awaiting;
                displaced.plans.clear();
                rejects("plan missing from incident", run(plan, approval, displaced, *po, now), ErrorCode::Conflict);
                auto substituted = plan;
                substituted.expiresAt += std::chrono::minutes{1};
                rejects("caller cannot extend a stored plan",
                        run(substituted, approval, awaiting, *po, now), ErrorCode::Conflict);
                rejects("Diagnosing is proposal-only", run(plan, approval, incident, *po, now), ErrorCode::Conflict);
                auto later = awaiting;
                later.status = IncidentStatus::Executing;
                ++later.revision;
                rejects("already-claimed phase cannot re-enter pre-claim gate",
                        run(plan, approval, later, *po, now), ErrorCode::Conflict);
                auto invalid = approval;
                invalid.decision = ApprovalDecision::Reject;
                rejects("reject decision stays blocked", run(plan, invalid, awaiting, *po, now), ErrorCode::ApprovalRequired);
                invalid = approval;
                invalid.incidentId = "different-incident";
                rejects("approval incident mismatch", run(plan, invalid, awaiting, *po, now), ErrorCode::ApprovalRequired);
                invalid = approval;
                --invalid.incidentRevision;
                rejects("approval revision mismatch", run(plan, invalid, awaiting, *po, now), ErrorCode::ApprovalRequired);
                invalid = approval;
                ++invalid.planRevision;
                rejects("plan revision mismatch", run(plan, invalid, awaiting, *po, now), ErrorCode::ApprovalRequired);
                invalid = approval;
                invalid.decidedAt = checkedAt + std::chrono::milliseconds(1);
                rejects("future approval", run(plan, invalid, awaiting, *po, checkedAt), ErrorCode::ApprovalRequired);
                rejects("plan expiry boundary", run(plan, approval, awaiting, *po, plan.expiresAt), ErrorCode::Expired);
                auto changed = *po;
                ++changed.identity.generation;
                rejects("changed ownership generation", run(plan, approval, awaiting, changed, checkedAt), ErrorCode::Stale);
                changed = *po;
                changed.state = ProcessState::Exited;
                rejects("force-stop requires running target", run(plan, approval, awaiting, changed, checkedAt), ErrorCode::Stale);
                auto startPlan = plan;
                startPlan.id = "separately-approved-start";
                startPlan.action = ActionId::StartStoppedOwnedTarget;
                auto startApproval = approval;
                startApproval.id = "start-approval";
                startApproval.planId = startPlan.id;
                auto startIncident = awaiting;
                startIncident.plans.push_back(startPlan);
                rejects("stop approval cannot authorize start", run(startPlan, approval, startIncident, changed, now),
                        ErrorCode::ApprovalRequired);
                rejects("start requires exited target", run(startPlan, startApproval, startIncident, *po, checkedAt),
                        ErrorCode::Stale);
                rejects("unverified stop history cannot be treated as an unexpected exit",
                        run(startPlan, startApproval, startIncident, changed, checkedAt), ErrorCode::Conflict);
                startIncident.kind = IncidentKind::ProcessExited;
                // This synthetic exit belongs to the evidence prefix at proposal time.
                changed.observedAt = now;
                startIncident.evidence = {Evidence{"exit", now, EvidenceKind::Process, changed}};
                startPlan.evidenceRefs = {"exit"};
                startIncident.plans = {startPlan};
                check("separate start approval passes pre-claim policy for unexpected exit",
                      std::holds_alternative<std::monostate>(run(startPlan, startApproval, startIncident, changed, now)));
            }
        }

        Incident contradicted{"exit", 1, IncidentStatus::Diagnosing, IncidentKind::ProcessExited, now,
            {Evidence{"old-exit", now, EvidenceKind::Process,
                      ProcessObservation{*ownerId, ProcessState::Exited, now, 7, false}}}, {}, {}, {}};
        const auto result = healthyBridge.diagnoseAndPropose(
            contradicted, 18090, "bookings-db", now - std::chrono::seconds(5), now, false, 2,
            "restart", 1, now + std::chrono::minutes(5));
        const auto* diagnosis = std::get_if<DiagnosisResult>(&result);
        check("running owner contradicts exit report", diagnosis && !diagnosis->proposedPlan &&
              !diagnosis->audit.matchedRuleId);
        (void)processOwner.forceStop(*ownerId, SteadyTime::clock::now() + std::chrono::seconds(5));
    }

    std::cout << "Workspace Integration Suite: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
