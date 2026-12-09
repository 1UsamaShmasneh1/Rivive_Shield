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

namespace rivive::p3_draft {

PlanPolicy::PlanPolicy(TargetConfiguration configuration)
    : configuration_(std::move(configuration)) {}

Status PlanPolicy::validate(const RepairPlan& plan, const Incident& incident, UtcTime now) const {
    if (plan.id.empty() || plan.incidentId != incident.id || plan.revision == 0 || plan.expiresAt <= now) {
        return Error{ErrorCode::InvalidArgument, "Plan metadata or expiry is invalid."};
    }
    if (plan.expectedProcess.controllerSessionId.empty() ||
        plan.expectedProcess.generation == 0 ||
        plan.expectedProcess.processId == 0 ||
        plan.expectedProcess.creationToken.empty()) {
        return Error{ErrorCode::NotOwner, "Plan lacks verified owned process identity."};
    }
    if (configuration_.executablePath.empty() || configuration_.loopbackPort == 0) {
        return Error{ErrorCode::InvalidArgument, "Target configuration is invalid."};
    }
    if (plan.action == ActionId::StartStoppedOwnedTarget) {
        if (incident.status != IncidentStatus::Diagnosing && incident.status != IncidentStatus::NeedsReview) {
            return Error{ErrorCode::Conflict, "Start plan invalid in current incident status."};
        }
    } else if (plan.action == ActionId::ForceStopOwnedTarget) {
        if (incident.status != IncidentStatus::Diagnosing) {
            return Error{ErrorCode::Conflict, "Force-stop plan invalid outside Diagnosing status."};
        }
    } else {
        return Error{ErrorCode::Unsupported, "Action is not on the allowlist."};
    }
    return std::monostate{};
}

Status PlanPolicy::revalidate(
    const RepairPlan& plan, const Approval& approval, const Incident& incident,
    const ProcessObservation& current, UtcTime now) const {
    auto base = validate(plan, incident, now);
    if (std::holds_alternative<Error>(base)) return base;
    if (approval.decision != ApprovalDecision::Approve ||
        approval.planId != plan.id || approval.planRevision != plan.revision ||
        approval.incidentRevision != incident.revision) {
        return Error{ErrorCode::ApprovalRequired, "Approval mismatch or expired."};
    }
    if (current.state == ProcessState::Unknown ||
        current.identity.controllerSessionId != plan.expectedProcess.controllerSessionId ||
        current.identity.generation != plan.expectedProcess.generation ||
        current.identity.processId != plan.expectedProcess.processId ||
        current.identity.creationToken != plan.expectedProcess.creationToken) {
        return Error{ErrorCode::Stale, "Current owned process generation mismatch."};
    }
    return std::monostate{};
}

} // namespace rivive::p3_draft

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

    // 1. رفض المسارات غير الآمنة والمهل المنتهية
    TargetConfiguration relCfg{"demo", "relative\\BookingBackend.exe", {}, tempDir, "db", 8080};
    WindowsOwnedDemoProcess relProc(relCfg, "sess-1");
    check("reject relative path", std::holds_alternative<Error>(relProc.start(SteadyTime::clock::now() + std::chrono::seconds(2))));

    TargetConfiguration missingCfg{"demo", tempDir + "\\missing_target_xyz.exe", {}, tempDir, "db", 8080};
    WindowsOwnedDemoProcess missingProc(missingCfg, "sess-1");
    check("reject missing exe", std::holds_alternative<Error>(missingProc.start(SteadyTime::clock::now() + std::chrono::seconds(2))));

    // 2. تشغيل عملية مملوكة ورصدها ورفض انتحال الجيل/PID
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

    // 3. اختبار إيقاف المتحكم (ForceStop) وعزله عن R1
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

    // 4. اختبار GetExtendedTcpTable على 127.0.0.1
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

    std::cout << "Windows RS-25 Proof Suite: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
