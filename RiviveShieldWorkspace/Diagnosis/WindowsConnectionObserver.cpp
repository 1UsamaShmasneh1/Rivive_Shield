#include "../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <chrono>
#include <vector>

namespace rivive::p3_draft {
namespace {

UtcTime utcNow() {
    return std::chrono::time_point_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now());
}

} // namespace

Result<ConnectionSnapshot> WindowsConnectionObserver::snapshot(
    const FlowKey& flow, const ProcessIdentity& expected) const {

    if (expected.controllerSessionId.empty() || expected.generation == 0 ||
        expected.processId == 0 || expected.creationToken.empty()) {
        return Error{ErrorCode::InvalidArgument, "Expected process identity is incomplete."};
    }
    if (flow.clientAddress != "127.0.0.1" || flow.serverAddress != "127.0.0.1" ||
        flow.clientPort == 0 || flow.serverPort == 0) {
        return Error{ErrorCode::InvalidArgument, "Flow must be valid IPv4 loopback endpoints."};
    }

    const UtcTime queryStarted = utcNow();

    ULONG bufferSize = 0;
    DWORD status = GetExtendedTcpTable(
        nullptr, &bufferSize, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
    if (status != ERROR_INSUFFICIENT_BUFFER || bufferSize == 0) {
        return Error{ErrorCode::InternalError,
                     "GetExtendedTcpTable size query failed with Win32 status " + std::to_string(status)};
    }

    std::vector<BYTE> buffer;
    constexpr int kMaxAttempts = 4;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        buffer.resize(bufferSize);
        status = GetExtendedTcpTable(
            buffer.data(), &bufferSize, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
        if (status == NO_ERROR) {
            break;
        }
        if (status != ERROR_INSUFFICIENT_BUFFER) {
            return Error{ErrorCode::InternalError,
                         "GetExtendedTcpTable failed with Win32 status " + std::to_string(status)};
        }
    }
    const UtcTime queryFinished = utcNow();
    if (status != NO_ERROR) {
        return Error{ErrorCode::LimitExceeded, "GetExtendedTcpTable size changed repeatedly."};
    }

    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buffer.data());
    const DWORD loopbackNet = htonl(INADDR_LOOPBACK);
    const USHORT expectedServerPortNet = htons(flow.serverPort);
    const USHORT expectedClientPortNet = htons(flow.clientPort);

    std::size_t exactMatches = 0;
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const MIB_TCPROW_OWNER_PID& row = table->table[i];
        if (row.dwState == MIB_TCP_STATE_ESTAB &&
            row.dwLocalAddr == loopbackNet &&
            row.dwRemoteAddr == loopbackNet &&
            static_cast<USHORT>(row.dwLocalPort) == expectedServerPortNet &&
            static_cast<USHORT>(row.dwRemotePort) == expectedClientPortNet) {

            if (static_cast<std::uint64_t>(row.dwOwningPid) != expected.processId) {
                return Error{ErrorCode::NotOwner, "Loopback flow is owned by a different PID."};
            }
            ++exactMatches;
        }
    }

    if (exactMatches == 0) {
        return Error{ErrorCode::NotFound, "No matching established loopback TCP row found."};
    }
    if (exactMatches > 1) {
        return Error{ErrorCode::OutcomeUncertain, "Ambiguous multiple TCP rows matched flow."};
    }

    return ConnectionSnapshot{
        flow,
        queryStarted,
        queryFinished,
        expected,
        Attribution::SnapshotCandidate
    };
}

} // namespace rivive::p3_draft
