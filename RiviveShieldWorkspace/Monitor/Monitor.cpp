#include "p3_draft.hpp"
#include <objbase.h>
#include <stdexcept>
#include <tuple>

namespace rivive::p3_draft {
namespace {
std::string evidenceId() {
    GUID id{};
    wchar_t text[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, text, 40))
        throw std::runtime_error("Could not allocate an evidence ID.");
    const std::wstring wide(text);
    std::string ascii;
    for (wchar_t ch : wide) ascii.push_back(static_cast<char>(ch)); // GUID text is ASCII.
    return ascii;
}
}
Monitor::Monitor(PacketCapture& capture, TcpStreamDecoder& tcp, HttpSessionTracker& http, OwnedDemoProcess& process,
                 const ConnectionObserver& connections, EvidenceSink sink, Now now)
    : capture_(capture), tcp_(tcp), http_(http), process_(process), connections_(connections),
      sink_(std::move(sink)), now_(std::move(now)) {}
Status Monitor::start(const CaptureConfiguration& cfg) {
    if (!sink_ || !now_ || !cfg.loopbackPort || cfg.maxPacketBytes < 44 ||
        !cfg.maxBufferedBytes || !cfg.maxFlows || !cfg.maxPairsPerFlow ||
        cfg.operationObservationLimit.count() <= 0 || cfg.flowIdleTimeout.count() <= 0)
        return Error{ErrorCode::InvalidArgument, "Invalid monitor configuration."};
    stop();
    return capture_.open(cfg);
}
Status Monitor::tick(Deadline deadline) {
    if (SteadyTime::clock::now() >= deadline)
        return Error{ErrorCode::Expired, "Observation deadline expired."};
    // Lifecycle changes must remain visible even when the port is silent.
    // Never use a TCP table row to manufacture a lifecycle observation.
    const auto observed = process_.observe();
    const auto* current = std::get_if<ProcessObservation>(&observed);
    if (!current) {
        if (!lastProcess_ || lastProcess_->state != ProcessState::Unknown)
            sink_({evidenceId(), now_(), EvidenceKind::Failure,
                   Error{ErrorCode::OutcomeUncertain, "Process observation unavailable."}});
        const bool lostIdentity = lastProcess_ && lastProcess_->state == ProcessState::Running;
        lastProcess_ = ProcessObservation{{}, ProcessState::Unknown, now_(), {}, false};
        if (lostIdentity) {
            http_.invalidateAll({ErrorCode::OutcomeUncertain, "Process identity unavailable."});
            http_.reset();
            tcp_.reset();
        }
    } else {
        const auto identity = [](const ProcessIdentity& p) {
            return std::tie(p.controllerSessionId, p.generation, p.processId, p.creationToken);
        };
        const bool changed = !lastProcess_ || identity(current->identity) != identity(lastProcess_->identity);
        const bool publish = changed || current->state != lastProcess_->state ||
            current->exitCode != lastProcess_->exitCode ||
            current->controllerRequestedStop != lastProcess_->controllerRequestedStop;
        if (lastProcess_ && (changed || (lastProcess_->state == ProcessState::Running &&
                                         current->state != ProcessState::Running))) {
            lastProcess_.reset();
            http_.invalidateAll({ErrorCode::OutcomeUncertain, "Target lifecycle changed."});
            http_.reset();
            tcp_.reset();
        }
        lastProcess_ = *current;
        if (publish) sink_({evidenceId(), current->observedAt, EvidenceKind::Process, *current});
    }
    const auto check = [&]() -> Status {
        const auto quality = capture_.statistics();
        if (const auto* err = std::get_if<Error>(&quality)) return *err;
        const auto& stats = std::get<CaptureStatistics>(quality);
        if (!stats.statisticsAvailable || stats.uncertain || stats.packetsDropped)
            return Error{ErrorCode::OutcomeUncertain, "Capture quality is unknown."};
        return std::monostate{};
    };
    Status result = check();
    if (std::holds_alternative<std::monostate>(result)) {
        // Expire old state before a late fragment can complete it.
        const auto before = SteadyTime::clock::now();
        http_.expire(before);
        tcp_.expire(before);
        const auto batch = capture_.readBatch(32, [&](const PacketView& p) {
            if (std::holds_alternative<std::monostate>(result)) result = check();
            if (std::holds_alternative<std::monostate>(result)) result = tcp_.accept(p);
        }, deadline);
        if (const auto* err = std::get_if<Error>(&batch)) result = *err;
        if (std::holds_alternative<std::monostate>(result)) result = check();
    }
    if (const auto* err = std::get_if<Error>(&result)) {
        http_.invalidateAll(*err);
        sink_({evidenceId(), now_(), EvidenceKind::Failure, *err});
        stop();
        return *err;
    }
    const auto t = std::chrono::steady_clock::now();
    http_.expire(t);
    tcp_.expire(t);
    return result;
}
void Monitor::receiveHttp(const HttpObservation& value) {
    auto record = value;
    record.ownerSnapshot.reset();
    if (lastProcess_ && lastProcess_->state == ProcessState::Running) {
        const auto& expected = lastProcess_->identity;
        const auto result = connections_.snapshot(record.flow, expected);
        const auto* row = std::get_if<ConnectionSnapshot>(&result);
        if (row && row->attribution == Attribution::SnapshotCandidate && row->expectedTarget &&
            row->flow == record.flow && row->queryStartedAt >= record.observedAt &&
            row->queryFinishedAt >= row->queryStartedAt && row->queryFinishedAt <= now_()) {
            const auto& id = *row->expectedTarget;
            if (id.generation && id.generation == expected.generation && id.processId &&
                id.processId == expected.processId && !id.controllerSessionId.empty() &&
                id.controllerSessionId == expected.controllerSessionId &&
                !id.creationToken.empty() && id.creationToken == expected.creationToken)
                record.ownerSnapshot = *row;
        }
    }
    sink_({evidenceId(), record.observedAt, EvidenceKind::Http, record});
}
void Monitor::stop() {
    http_.invalidateAll({ErrorCode::OutcomeUncertain, "Capture session ended."});
    http_.reset();
    tcp_.reset();
    capture_.close();
    lastProcess_.reset();
}
}
