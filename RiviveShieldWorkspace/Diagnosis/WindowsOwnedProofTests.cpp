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
            Evidence{"ev-proc-1", now, EvidenceKind::Process, ProcessObservation{ownerId, ProcessState::Running, now, std::nullopt, false}}, Evidence{"ev-http-1", now - std::chrono::seconds(1), EvidenceKind::Http, obs1},
            Evidence{"ev-http-2", now, EvidenceKind::Http, obs2}
        },
        {},
        {},
        {}
    };
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--owned-test-worker") {
        std::this_thread::sleep_for(std::chrono::seconds{15});
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--owned-exit-worker") {
        std::this_thread::sleep_for(std::chrono::milliseconds{350});
        return 7;
    }
    if (argc != 1) return 2;
    unsigned passed = 0, failed = 0;
    const auto check = [&](const char* name, bool ok) {
        if (ok) ++passed;
        else { ++failed; std::cerr << "[FAIL] " << name << "\n"; }
    };

    const std::string testPath = ownTestExecutable();
    const std::string tempDir = resolveTempDir();
    check("project fixture paths", !testPath.empty() && !tempDir.empty());

    // 1. Reject unsafe and non-existent paths
    TargetConfiguration relCfg{"demo", "relative\\BookingBackend.exe", {}, tempDir, "db", 8080};
    WindowsOwnedDemoProcess relProc(relCfg, "sess-1");
    check("reject relative path", std::holds_alternative<Error>(relProc.start(SteadyTime::clock::now() + std::chrono::seconds(2))));

    TargetConfiguration missingCfg{"demo", tempDir + "\\missing_target_xyz.exe", {}, tempDir, "db", 8080};
    WindowsOwnedDemoProcess missingProc(missingCfg, "sess-1");
    check("reject missing exe", std::holds_alternative<Error>(missingProc.start(SteadyTime::clock::now() + std::chrono::seconds(2))));

    // 2. Launch owned process and verify PID/generation/token
    TargetConfiguration runCfg{"demo", testPath, {"--owned-exit-worker"}, tempDir, "bookings", 18080};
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
        check("unexpected exit observed", sawExited && code.has_value() && *code == 7);
        const auto observation = owner.observe();
        const auto* exited = std::get_if<ProcessObservation>(&observation);
        if (!exited || exited->state != ProcessState::Exited || exited->controllerRequestedStop) return 1;
        PlanPolicy policy(runCfg);
        WindowsConnectionObserver observer;
        OwnedDiagnosisBridge bridge(owner, observer, policy);
        const auto at = utcNowMs();
        Incident incident{"exit", 1, IncidentStatus::Diagnosing, IncidentKind::ProcessExited, at,
                          {Evidence{"exit-observed", exited->observedAt, EvidenceKind::Process, *exited}}, {}, {}, {}};
        auto result = bridge.diagnoseAndPropose(incident, 18080, "bookings", at - std::chrono::seconds(5),
                                                at, false, 2, "start", 1, at + std::chrono::minutes(1));
        const auto* diagnosis = std::get_if<DiagnosisResult>(&result);
        check("P01 R1 references the unexpected exit and only proposes a start",
              diagnosis && diagnosis->audit.matchedRuleId == "RS25-R1" && diagnosis->proposedPlan &&
              diagnosis->proposedPlan->action == ActionId::StartStoppedOwnedTarget &&
              diagnosis->proposedPlan->evidenceRefs == std::vector<EvidenceId>{"exit-observed"});
        if (diagnosis && diagnosis->proposedPlan) {
            const auto& plan = *diagnosis->proposedPlan;
            incident.status = IncidentStatus::AwaitingApproval;
            ++incident.revision;
            incident.plans.push_back(plan);
            const Approval decision{"start-ok", plan.id, plan.revision, incident.id, incident.revision,
                                    ApprovalDecision::Approve, utcNowMs(), "test operator"};
            const auto live = owner.observe();
            const auto* current = std::get_if<ProcessObservation>(&live);
            check("P01 pre-claim accepts the exact unexpectedly exited generation", current &&
                  std::holds_alternative<std::monostate>(
                      policy.revalidate(plan, decision, incident, *current, utcNowMs())));
            const auto after = owner.observe();
            const auto* finalState = std::get_if<ProcessObservation>(&after);
            check("P01 pre-claim approval alone never starts the worker", finalState &&
                  finalState->state == ProcessState::Exited && finalState->identity.generation == id->generation);
        }
    }

    // 3. ForceStop isolation from R1
    TargetConfiguration stopCfg{"demo", testPath, {"--owned-test-worker"}, tempDir, "bookings", 18081};
    WindowsOwnedDemoProcess stopOwner(stopCfg, "sess-win-b");
    auto st2 = stopOwner.start(SteadyTime::clock::now() + std::chrono::seconds(5));
    check("start owned stop fixture", std::holds_alternative<ProcessIdentity>(st2));
    if (const auto* id2 = std::get_if<ProcessIdentity>(&st2)) {
        check("forceStop owned", std::holds_alternative<std::monostate>(stopOwner.forceStop(*id2, SteadyTime::clock::now() + std::chrono::seconds(5))));
        auto obs2 = stopOwner.observe();
        const auto* po2 = std::get_if<ProcessObservation>(&obs2);
        check("controllerRequestedStop set", po2 && po2->state == ProcessState::Exited && po2->controllerRequestedStop);
        if (!po2) return 1;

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
    const int startup = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (startup != 0) {
        std::cerr << "[FAIL] WSAStartup " << startup << '\n';
        return 1;
    }
    {
        const auto socketFailure = [](const char* operation) {
            std::cerr << "[FAIL] loopback " << operation << " WSA error " << WSAGetLastError() << '\n';
            return 1;
        };
        SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (srv == INVALID_SOCKET) return socketFailure("server socket");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        addr.sin_port = 0;
        if (bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return socketFailure("bind");
        if (listen(srv, 1) != 0) return socketFailure("listen");
        int len = sizeof(addr);
        if (getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return socketFailure("server endpoint");
        const std::uint16_t sPort = ntohs(addr.sin_port);

        SOCKET cli = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (cli == INVALID_SOCKET) return socketFailure("client socket");
        if (connect(cli, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return socketFailure("connect");
        SOCKET acc = accept(srv, nullptr, nullptr);
        if (acc == INVALID_SOCKET) return socketFailure("accept");
        sockaddr_in cAddr{};
        int cLen = sizeof(cAddr);
        if (getsockname(cli, reinterpret_cast<sockaddr*>(&cAddr), &cLen) != 0) return socketFailure("client endpoint");
        const std::uint16_t cPort = ntohs(cAddr.sin_port);

        WindowsConnectionObserver observer;
        const ProcessIdentity selfId{"sess-tcp", 1, static_cast<std::uint64_t>(GetCurrentProcessId()), "win-ct-self"};
        const FlowKey flow{"127.0.0.1", cPort, "127.0.0.1", sPort};
        auto snap = observer.snapshot(flow, selfId);
        if (const auto* error = std::get_if<Error>(&snap)) std::cerr << error->sanitizedMessage << '\n';
        check("TCP loopback corroborated", std::holds_alternative<ConnectionSnapshot>(snap));

        const ProcessIdentity otherId{"sess-tcp", 1, static_cast<std::uint64_t>(GetCurrentProcessId() + 9999), "win-ct-other"};
        const auto foreign = observer.snapshot(flow, otherId);
        const auto* error = std::get_if<Error>(&foreign);
        check("reject foreign PID TCP", error && error->code == ErrorCode::NotOwner);

        closesocket(acc); closesocket(cli); closesocket(srv);
        WSACleanup();
    }

    // 5. Loopback re-verification failures must not fall back to stale snapshot
    TargetConfiguration liveCfg{"demo", testPath, {"--owned-test-worker"}, tempDir, "bookings", 18082};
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
              diagInternal != nullptr && !diagInternal->proposedPlan && !diagInternal->audit.matchedRuleId);

        // 5b. LimitExceeded during re-verification -> must NOT propose ForceStopOwnedTarget
        StubConnectionObserver limitErrObs(StubConnectionObserver::Mode::FailLimitExceeded);
        OwnedDiagnosisBridge limitErrBridge(liveOwner, limitErrObs, realPolicy);
        auto resLimit = limitErrBridge.diagnoseAndPropose(
            incLoop, 18082, "bookings", now - std::chrono::seconds(5), now, false, 2,
            "plan-limit", 1, now + std::chrono::minutes(5));
        const auto* diagLimit = std::get_if<DiagnosisResult>(&resLimit);
        check("no force-stop on LimitExceeded",
              diagLimit != nullptr && !diagLimit->proposedPlan && !diagLimit->audit.matchedRuleId);

        // 5c. Healthy path -> live re-verification succeeds and proposes ForceStopOwnedTarget via real PlanPolicy
        StubConnectionObserver healthyObs(StubConnectionObserver::Mode::Verified);
        OwnedDiagnosisBridge healthyBridge(liveOwner, healthyObs, realPolicy);
        auto resHealthy = healthyBridge.diagnoseAndPropose(
            incLoop, 18082, "bookings", now - std::chrono::seconds(5), now, false, 2,
            "plan-healthy", 1, now + std::chrono::minutes(5));
        const auto* diagHealthy = std::get_if<DiagnosisResult>(&resHealthy);
        check("force-stop proposed on healthy reverify", diagHealthy != nullptr && diagHealthy->proposedPlan.has_value() && diagHealthy->proposedPlan->action == ActionId::ForceStopOwnedTarget);

        (void)liveOwner.forceStop(*idLive, SteadyTime::clock::now() + std::chrono::seconds(5));
    }

    std::cout << "Windows RS-25 Proof Suite: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
