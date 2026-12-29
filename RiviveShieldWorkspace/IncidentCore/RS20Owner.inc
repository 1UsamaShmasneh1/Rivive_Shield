// Included inside the serialized owner loop, after all currently queued work.
// Only proposals and checks are generated here. No dispatch or decisions.
const auto progress = [&]() -> Status {
    using namespace std::chrono_literals;
    using S = IncidentStatus;
    const auto snapshot = core_.view();
    const auto* v = std::get_if<OperatorView>(&snapshot);
    if (!v || !v->durable || v->repairsBlocked || !v->current) return std::monostate{};
    const auto& record = *v->current;
    const auto& i = record.incident;
    if (i.evidence.empty() || (i.status != S::Detected && i.status != S::Diagnosing &&
        i.status != S::NeedsReview)) return std::monostate{};
    const auto clock = [] { return std::chrono::time_point_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now()); };
    const auto at = clock();
    const auto key = i.id + "-" + std::to_string(i.revision);
    const auto queue = [&](auto value) {
        return core_.enqueue({"next-" + key, i.id, i.revision, clock(), std::move(value)});
    };
    const auto observed = process_.observe();
    const auto* live = std::get_if<ProcessObservation>(&observed);
    if (!live || !live->identity.generation) return std::monostate{};
    const auto& last = i.evidence.back();
    if (i.status == S::Detected) {
        if (i.kind == IncidentKind::HttpErrorResponse) {
            // Allow a second independent response. Never use silence as error #2.
            if (i.evidence.size() < 2 && at < i.detectedAt + 2s) return std::monostate{};
            if (live->state == ProcessState::Running && last.kind == EvidenceKind::Http)
                return queue(Evidence{"proc-" + key, live->observedAt, EvidenceKind::Process, *live});
        }
        return queue(ControlEvent{ControlEventKind::BeginDiagnosis, {}, "Observe"});
    }
    const auto& cfg = fixedTarget;
    const PlanPolicy policy(cfg);
    const WindowsConnectionObserver connections;
    rivive::rs25::OwnedDiagnosisBridge bridge(process_, connections, policy);
    const auto& db = cfg.bookingDatabasePath;
    const auto planId = "P-" + key;
    const auto revision = i.plans.empty() ? Version{1} : i.plans.back().revision + 1;
    if (i.status == S::Diagnosing && i.plans.empty()) {
        const auto proposal = bridge.diagnoseAndPropose(i, cfg.loopbackPort, db, at - 5s, at,
            false, 2, planId, revision, at + 5s);
        if (const auto* result = std::get_if<DiagnosisResult>(&proposal)) return queue(*result);
        return queue(DiagnosisResult{i.kind, {}, {"RS25-P3-R2-v1", {}, {}, at},
            "No verified rule supports recovery."});
    }
    if (i.status != S::NeedsReview || i.plans.empty() || i.plans.back().action != ActionId::ForceStopOwnedTarget ||
        record.executions.empty() || record.executions.back().outcome != ExecutionOutcome::Applied ||
        !record.executions.back().resultingProcess || live->state != ProcessState::Exited ||
        !live->controllerRequestedStop || !record.verifications.empty()) return std::monostate{};
    // Only the monitor can supply the new independent stop observation.
    const auto* stopped = std::get_if<ProcessObservation>(&last.observation);
    if (stopped && stopped->controllerRequestedStop && stopped->state == ProcessState::Exited &&
        stopped->identity.controllerSessionId == live->identity.controllerSessionId &&
        stopped->identity.creationToken == live->identity.creationToken &&
        stopped->identity.generation == live->identity.generation &&
        stopped->identity.processId == live->identity.processId &&
        stopped->observedAt >= record.executions.back().finishedAt) {
        const auto audit = DatabaseVerifier{}.check(db, *stopped, deadline());
        if (const auto* e = std::get_if<Error>(&audit))
            return queue(Evidence{"check-" + key, clock(), EvidenceKind::Failure, *e});
        const auto& check = std::get<DatabaseCheck>(audit);
        return queue(Evidence{"check-" + key, check.checkedAt, EvidenceKind::Database, check});
    }
    const auto* check = std::get_if<DatabaseCheck>(&last.observation);
    if (!check || check->integrity != CheckOutcome::Passed || check->foreignKeys != CheckOutcome::Passed ||
        !check->writersConfirmedStopped) return std::monostate{};
    const auto proposed = bridge.proposePostStopStart(i, live->identity, db, *check, true, at - 5s,
        at, planId, revision, at + 5s);
    if (const auto* e = std::get_if<Error>(&proposed)) return *e;
    const auto& plan = std::get<RepairPlan>(proposed);
    return queue(DiagnosisResult{i.kind, plan, {"RS25-P3-R2-v1", {}, plan.evidenceRefs, at}, plan.explanation});
};
