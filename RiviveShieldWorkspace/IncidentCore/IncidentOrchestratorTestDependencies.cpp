// Test doubles for the coordinator suite only. The desktop integration
// links the Windows executor and verifier in IncidentRuntime/Recovery.cpp.
#include "p3_draft.hpp"

namespace rivive::p3_draft {

// No capture adapter is linked in this target. A controlled PacketCapture
// provides a deterministic tick boundary and never opens an interface.
TcpStreamDecoder::TcpStreamDecoder(CaptureConfiguration cfg, StreamSink sink)
    : configuration_(std::move(cfg)), sink_(std::move(sink)), reassembly_(nullptr), acceptedBytes_(0) {}
TcpStreamDecoder::~TcpStreamDecoder() = default;
HttpSessionTracker::HttpSessionTracker(CaptureConfiguration cfg, HttpSink sink, Now now)
    : configuration_(std::move(cfg)), sink_(std::move(sink)), now_(std::move(now)), parserSettings_(nullptr) {}
HttpSessionTracker::~HttpSessionTracker() = default;
Monitor::Monitor(PacketCapture& capture, TcpStreamDecoder& tcp, HttpSessionTracker& http, OwnedDemoProcess& process,
                 const ConnectionObserver& connections, EvidenceSink sink, Now now)
    : capture_(capture), tcp_(tcp), http_(http), process_(process), connections_(connections),
      sink_(std::move(sink)), now_(std::move(now)) {}
Status Monitor::start(const CaptureConfiguration& cfg) { return capture_.open(cfg); }
Status Monitor::tick(Deadline deadline) {
    const auto batch = capture_.readBatch(1, {}, deadline);
    if (const auto* error = std::get_if<Error>(&batch)) return *error;
    return std::monostate{};
}
void Monitor::stop() { capture_.close(); }

#ifndef RS18_NATIVE_RECOVERY
DiagnosticAgent::DiagnosticAgent(const PlanPolicy& policy, Now now)
    : policy_(policy), now_(std::move(now)) {}

RepairExecutor::RepairExecutor(OwnedDemoProcess& target, IncidentRepository& repository,
                               const PlanPolicy& policy, Now now)
    : target_(target), repository_(repository), policy_(policy), now_(std::move(now)) {}

RecoveryVerifier::RecoveryVerifier(OwnedDemoProcess& target, const DatabaseVerifier& database,
                                   TargetConfiguration configuration, Now now)
    : target_(target), database_(database), configuration_(std::move(configuration)), now_(std::move(now)) {}

Result<ExecutionResult> RepairExecutor::executeOnce(const PlanId&, const ApprovalId&, const AttemptId& aid,
                                                     const IncidentId& id, Deadline) {
    const auto loaded = repository_.load(id);
    if (const auto* e = std::get_if<Error>(&loaded)) return *e;
    const auto& prepared = std::get<IncidentRecord>(loaded);
    const auto claim = repository_.claimDispatch(id, aid, prepared.recordVersion, now_());
    if (const auto* error = std::get_if<Error>(&claim)) return *error;
    if (prepared.incident.plans.back().action == ActionId::StartStoppedOwnedTarget) {
        const auto observation = target_.observe();
        if (const auto* error = std::get_if<Error>(&observation)) return *error;
        return ExecutionResult{aid, ExecutionOutcome::Applied, std::get<ProcessObservation>(observation), {}, now_()};
    }
    return ExecutionResult{aid, ExecutionOutcome::KnownFailure, {}, Error{ErrorCode::Busy, "test refusal"}, now_()};
}

Result<VerificationBatch> RecoveryVerifier::verify(const RepairPlan&, const RepairAttempt& attempt,
    const ExecutionResult&, const DatabaseCheck& db, const std::vector<Evidence>& later, Deadline) const {
    if (db.configuredDatabaseKey != "test-db" || later.size() != 3)
        return Error{ErrorCode::Conflict, "Unexpected proof input"};
    return VerificationBatch{attempt.id, CheckOutcome::Passed, CheckOutcome::Passed, CheckOutcome::Passed, later};
}
#endif

} // namespace rivive::p3_draft
