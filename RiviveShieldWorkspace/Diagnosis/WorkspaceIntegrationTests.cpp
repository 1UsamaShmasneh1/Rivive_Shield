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

namespace {
using namespace rivive::p3_draft;
using namespace rivive::rs25;

std::string resolveCmdExePath() {
    wchar_t sysDir[MAX_PATH]{};
    const UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return {};
    std::filesystem::path p(sysDir);
    p /= L"cmd.exe";
    return p.u8string();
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

int main() {
    unsigned passed = 0, failed = 0;
    const auto check = [&](const char* name, bool ok) {
        if (ok) ++passed;
        else { ++failed; std::cerr << "[FAIL] " << name << "\n"; }
    };

    const std::string cmdPath = resolveCmdExePath();
    const std::string tempDir = resolveTempDir();
    TargetConfiguration cfg{"workspace-demo", cmdPath, {"/c", "ping -n 15 127.0.0.1 >nul"}, tempDir, "bookings-db", 18090};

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
            const auto& plan = *diagOk->proposedPlan; const Approval approval{"app-1", plan.id, plan.revision, incident.id, incident.revision, ApprovalDecision::Approve, now, "admin"};
            auto liveObs = processOwner.observe();
            const auto* po = std::get_if<ProcessObservation>(&liveObs);
            check("integration: real PlanPolicy::revalidate passes",
                  po != nullptr && std::holds_alternative<std::monostate>(
                      realPolicy.revalidate(*diagOk->proposedPlan, approval, incident, *po, now)));
        }

        (void)processOwner.forceStop(*ownerId, SteadyTime::clock::now() + std::chrono::seconds(5));
    }

    std::cout << "Workspace Integration Suite: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
