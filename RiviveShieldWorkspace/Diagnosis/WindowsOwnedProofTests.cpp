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

class StubConnectionObserver final : public ConnectionObserver {
public:
    enum class Mode {
        Verified,
        FailInternalError,
        FailLimitExceeded
    };

    explicit StubConnectionObserver(Mode mode) : mode_(mode) {}

    Result<ConnectionSnapshot> snapshot(
        const FlowKey& flow, const ProcessIdentity& expectedOwner) const override {
        const UtcTime t = utcNowMs();
        if (mode_ == Mode::FailInternalError) {
            return Error{ErrorCode::InternalError, "GetExtendedTcpTable transient failure"};
        }
        if (mode_ == Mode::FailLimitExceeded) {
            return Error{ErrorCode::LimitExceeded, "TCP table scan limit exceeded"};
        }
        return ConnectionSnapshot{flow, t, t, expectedOwner, Attribution::SnapshotCandidate};
    }

private:
    Mode mode_;
};

Incident makeLoopbackErrorIncident(
    const ProcessIdentity& ownerId,
    const FlowKey& flow,
    UtcTime now) {
    ConnectionSnapshot staleCandidate{flow, now - std::chrono::seconds(2), now - std::chrono::seconds(1), ownerId, Attribution::SnapshotCandidate};
    HttpObservation obs1{flow, 1, HttpMethod::Get, HttpOutcome::Completed, 500, std::nullopt, now - std::chrono::seconds(1), false, staleCandidate};
    HttpObservation obs2{flow, 2, HttpMethod::Post, HttpOutcome::Completed, 503, std::nullopt, now, false, staleCandidate};
    return Incident{
        "inc-loopback-1",
        1,
        IncidentStatus::Diagnosing,
        IncidentKind::HttpErrorResponse,
        now,
        {
            Evidence{"ev-http-1", now - std::chrono::seconds(1), EvidenceKind::Http, obs1},
            Evidence{"ev-http-2", now, EvidenceKind::Http, obs2}
        },
        {},
        {},
        {}
    };
}
} // namespace

int main() {
    unsigned passed = 0, failed = 0;
    const auto check = [&](const char* name, bool ok) {
        if (ok) ++passed;
        else { ++failed; std::cerr << "[FAIL] " << name << "\n"; }
    };

    const std::string cmdPath = resolveCmdExePath();
    const std::string tempDir = resolveTempDir();
    check("system paths", !cmdPath.empty() && !tempDir.empty());

    // 1. Reject unsafe and non-existent paths
    TargetConfiguration relCfg{"demo", "relative\\BookingBackend.exe", {}, tempDir, "db", 8080};
    WindowsOwnedDemoProcess relProc(relCfg, "sess-1");
    check("reject relative path", std::holds_alternative<Error>(relProc.start(SteadyTime::clock::now() + std::chrono::seconds(2))));

    TargetConfiguration missingCfg{"demo", tempDir + "\\missing_target_xyz.exe", {}, tempDir, "db", 8080};
    WindowsOwnedDemoProcess missingProc(missingCfg, "sess-1");
    check("reject missing exe", std::holds_alternative<Error>(missingProc.start(SteadyTime::clock::now() + std::chrono::seconds(2))));

    // 2. Launch owned process and verify PID/generation/token
    TargetConfiguration runCfg{"demo", cmdPath, {"/c", "ping -n 2 127.0.0.1 >nul & exit /b 7"}, tempDir, "bookings", 18080};
    WindowsOwnedDemoProcess owner(runCfg, "sess-win-a");
    auto started = owner.start(SteadyTime::clock::now() + std::chrono::seconds(5));
    const auto* id = std::get_if<ProcessIdentity>(&started);
    check("owned launch", id != nullptr && id->generation == 1 && id->processId != 0 && !id->creationToken.empty());

    if (id != nullptr) {
        check("reject dup start", std::holds_alternative<Error>(owner.start(SteadyTime::clock::now() + std::chrono::seconds(1))));
        ProcessIdentity fakeToken = *id;
        fakeToken.creationToken = "win-ct-0000000000000001";
        check("reject reused PID token", std::holds_alternative<Error>(owner.forceStop(fakeToken, SteadyTime::clock::now() + std::chrono::seconds(1))));

        bool sawExited = false;
        std::optional<std::uint32_t> code;
        for (int i = 0; i < 40; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            auto obs = owner.observe();
            if (const auto* po = std::get_if<ProcessObservation>(&obs); po && po->state == ProcessState::Exited) {
                sawExited = true;
                code = po->exitCode;
                break;
            }
        }
        check("clean exit observed", sawExited && code.has_value() && *code == 7);
    }

    // 3. ForceStop isolation from R1
    TargetConfiguration stopCfg{"demo", cmdPath, {"/c", "ping -n 10 127.0.0.1 >nul"}, tempDir, "bookings", 18081};
    WindowsOwnedDemoProcess stopOwner(stopCfg, "sess-win-b");
    auto st2 = stopOwner.start(SteadyTime::clock::now() + std::chrono::seconds(5));
    if (const auto* id2 = std::get_if<ProcessIdentity>(&st2)) {
        check("forceStop owned", std::holds_alternative<std::monostate>(stopOwner.forceStop(*id2, SteadyTime::clock::now() + std::chrono::seconds(5))));
        auto obs2 = stopOwner.observe();
        const auto* po2 = std::get_if<ProcessObservation>(&obs2);
        check("controllerRequestedStop set", po2 && po2->state == ProcessState::Exited && po2->controllerRequestedStop);

        PlanPolicy policy(stopCfg);
        WindowsConnectionObserver tcpObs;
        OwnedDiagnosisBridge bridge(stopOwner, tcpObs, policy);
        const UtcTime now = utcNowMs();
        Incident inc{"inc-1", 1, IncidentStatus::Diagnosing, IncidentKind::ProcessExited, now,
            {Evidence{"ev-1", now, EvidenceKind::Process, *po2}}, {}, {}, {}};
        auto diag = bridge.diagnoseAndPropose(inc, 18081, "bookings", now - std::chrono::seconds(5), now, false, 2, "p1", 1, now + std::chrono::minutes(5));
        check("no R1 after requested stop", std::holds_alternative<DiagnosisResult>(diag) && !std::get<DiagnosisResult>(diag).proposedPlan.has_value());
    }

    // 4. Real 127.0.0.1 GetExtendedTcpTable attribution
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
        SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        addr.sin_port = 0;
        bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        listen(srv, 1);
        int len = sizeof(addr);
        getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &len);
        const std::uint16_t sPort = ntohs(addr.sin_port);

        SOCKET cli = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        connect(cli, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        SOCKET acc = accept(srv, nullptr, nullptr);
        sockaddr_in cAddr{};
        int cLen = sizeof(cAddr);
        getsockname(cli, reinterpret_cast<sockaddr*>(&cAddr), &cLen);
        const std::uint16_t cPort = ntohs(cAddr.sin_port);

        WindowsConnectionObserver observer;
        const ProcessIdentity selfId{"sess-tcp", 1, static_cast<std::uint64_t>(GetCurrentProcessId()), "win-ct-self"};
        const FlowKey flow{"127.0.0.1", cPort, "127.0.0.1", sPort};
        auto snap = observer.snapshot(flow, selfId);
        check("TCP loopback corroborated", std::holds_alternative<ConnectionSnapshot>(snap));

        const ProcessIdentity otherId{"sess-tcp", 1, static_cast<std::uint64_t>(GetCurrentProcessId() + 9999), "win-ct-other"};
        check("reject foreign PID TCP", std::holds_alternative<Error>(observer.snapshot(flow, otherId)));

        closesocket(acc); closesocket(cli); closesocket(srv);
        WSACleanup();
    }

    // 5. Loopback re-verification failures must not fall back to stale snapshot
    TargetConfiguration liveCfg{"demo", cmdPath, {"/c", "ping -n 15 127.0.0.1 >nul"}, tempDir, "bookings", 18082};
    WindowsOwnedDemoProcess liveOwner(liveCfg, "sess-win-reverify");
    auto stLive = liveOwner.start(SteadyTime::clock::now() + std::chrono::seconds(5));
    const auto* idLive = std::get_if<ProcessIdentity>(&stLive);
    check("launch for loopback reverify", idLive != nullptr);
    if (idLive != nullptr) {
        PlanPolicy realPolicy(liveCfg);
        const FlowKey loopFlow{"127.0.0.1", 51234, "127.0.0.1", 18082};
        const UtcTime now = utcNowMs();
        const Incident incLoop = makeLoopbackErrorIncident(*idLive, loopFlow, now);

        // 5a. InternalError during re-verification -> must NOT propose ForceStopOwnedTarget
        StubConnectionObserver internalErrObs(StubConnectionObserver::Mode::FailInternalError);
        OwnedDiagnosisBridge internalErrBridge(liveOwner, internalErrObs, realPolicy);
        auto resInternal = internalErrBridge.diagnoseAndPropose(
            incLoop, 18082, "bookings", now - std::chrono::seconds(5), now, false, 2,
            "plan-internal", 1, now + std::chrono::minutes(5));
        const auto* diagInternal = std::get_if<DiagnosisResult>(&resInternal);
        check("no force-stop on InternalError",
              diagInternal != nullptr && !diagInternal->proposedPlan.has_value() && !diagInternal->proposedPlan.has_value());

        // 5b. LimitExceeded during re-verification -> must NOT propose ForceStopOwnedTarget
        StubConnectionObserver limitErrObs(StubConnectionObserver::Mode::FailLimitExceeded);
        OwnedDiagnosisBridge limitErrBridge(liveOwner, limitErrObs, realPolicy);
        auto resLimit = limitErrBridge.diagnoseAndPropose(
            incLoop, 18082, "bookings", now - std::chrono::seconds(5), now, false, 2,
            "plan-limit", 1, now + std::chrono::minutes(5));
        const auto* diagLimit = std::get_if<DiagnosisResult>(&resLimit);
        check("no force-stop on LimitExceeded",
              diagLimit != nullptr && !diagLimit->proposedPlan.has_value() && !diagLimit->proposedPlan.has_value());

        // 5c. Healthy path -> live re-verification succeeds and proposes ForceStopOwnedTarget via real PlanPolicy
        StubConnectionObserver healthyObs(StubConnectionObserver::Mode::Verified);
        OwnedDiagnosisBridge healthyBridge(liveOwner, healthyObs, realPolicy);
        auto resHealthy = healthyBridge.diagnoseAndPropose(
            incLoop, 18082, "bookings", now - std::chrono::seconds(5), now, false, 2,
            "plan-healthy", 1, now + std::chrono::minutes(5));
        const auto* diagHealthy = std::get_if<DiagnosisResult>(&resHealthy);
        check("force-stop proposed on healthy reverify",
              diagHealthy != nullptr &&
              diagHealthy->proposedPlan.has_value() &&
              *diagHealthy->proposedPlan == ActionId::ForceStopOwnedTarget &&
              diagHealthy->proposedPlan.has_value() &&
              diagHealthy->proposedPlan->action == ActionId::ForceStopOwnedTarget);

        (void)liveOwner.forceStop(*idLive, SteadyTime::clock::now() + std::chrono::seconds(5));
    }

    std::cout << "Windows RS-25 Proof Suite: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
