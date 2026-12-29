#pragma once
#include "p3_draft.hpp"
#include "CompiledRuleCatalogue.h"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <set>

namespace {
using namespace rivive::p3_draft;
using namespace std::chrono_literals;
inline UtcTime utcNow() {
    return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
}
inline void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
template<typename T> T take(Result<T> value) {
    if (auto* e = std::get_if<Error>(&value)) throw std::runtime_error(e->sanitizedMessage);
    return std::get<T>(std::move(value));
}
#include "Wire.inc"

struct Target final : OwnedDemoProcess {
    ProcessIdentity id{"local-session", 1, 1234, "creation-1"};
    ProcessState state = ProcessState::Running;
    bool fail = false, requested = false;
    int mutations = 0;
    Result<ProcessIdentity> start(Deadline) override { ++mutations; return id; }
    Result<ProcessObservation> observe() override {
        if (fail) return Error{ErrorCode::InternalError, "scripted read failure"};
        return ProcessObservation{id, state, utcNow(), {}, requested};
    }
    Status requestGracefulStop(const ProcessIdentity&, Deadline) override { ++mutations; return std::monostate{}; }
    Status forceStop(const ProcessIdentity&, Deadline) override { ++mutations; return std::monostate{}; }
};
struct Snapshots final : ConnectionObserver {
    int fault = 0;
    Result<ConnectionSnapshot> snapshot(const FlowKey& f, const ProcessIdentity& id) const override {
        if (fault == 1) return Error{ErrorCode::NotFound, "No current row."};
        auto t = utcNow();
        ConnectionSnapshot row{f, t, t, id, Attribution::SnapshotCandidate};
        if (fault == 2) ++row.expectedTarget->generation;
        if (fault == 3) ++row.flow.clientPort;
        if (fault == 4) row.queryFinishedAt -= 1s;
        if (fault == 5) row.expectedTarget->creationToken = "reused";
        if (fault == 6) row.queryStartedAt -= 10s;
        if (fault == 7) row.attribution = Attribution::Unknown;
        return row;
    }
};
inline CaptureConfiguration limits(std::uint16_t port = 18123) {
    return {R"(\Device\NPF_Loopback)", port, 65535, 40960, 16, 8, 5s, 2s};
}
const std::string get = "GET /GET_MARKER HTTP/1.1\r\nHost: localhost\r\n\r\n";
const std::string post = "POST /POST_MARKER HTTP/1.1\r\nHost: localhost\r\nAuthorization: Bearer FAKE_MARKER\r\n"
                         "Content-Length: 11\r\n\r\nBODY_MARKER";
const std::string ok = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}";
const std::string created = "HTTP/1.1 201 Created\r\nContent-Length: 2\r\n\r\n{}";
const std::string error500 = "HTTP/1.1 500 Error\r\nContent-Length: 4\r\n\r\nOOPS";
}
