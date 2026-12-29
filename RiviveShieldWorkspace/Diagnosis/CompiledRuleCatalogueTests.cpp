#include "CompiledRuleCatalogue.h"
#include <iostream>

using namespace rivive::p3_draft;
int main() {
    const UtcTime begin{std::chrono::milliseconds{100}};
    const UtcTime at{std::chrono::milliseconds{120}};
    const UtcTime end{std::chrono::milliseconds{200}};
    const ProcessIdentity own{"session", 1, 10, "token"};
    const FlowKey flow{"127.0.0.1", 50100, "127.0.0.1", 8080};
    const auto process = [&](ProcessState state, bool requested = false) {
        return Evidence{"proc", at, EvidenceKind::Process, ProcessObservation{own, state, at, {}, requested}};
    };
    const auto http = [&](const char* id, std::uint64_t ordinal, unsigned code) {
        return Evidence{id, at, EvidenceKind::Http,
            HttpObservation{flow, ordinal, HttpMethod::Get, HttpOutcome::Completed, code, {}, at, false,
                ConnectionSnapshot{flow, at, at, own, Attribution::SnapshotCandidate}}};
    };
    const auto failDb = Evidence{"db", at, EvidenceKind::Database,
        DatabaseCheck{CheckOutcome::Failed, CheckOutcome::Passed, true, at, "", own, "bookings"}};
    const auto run = [&](IncidentKind k, std::vector<Evidence> all,
                         std::vector<EvidenceId> verified = {"a", "b", "c"}, bool over = false,
                         std::size_t threshold = 2) {
        const Incident inc{"id", 1, IncidentStatus::Diagnosing, k, at, std::move(all), {}, {}, {}};
        return rivive::rs25::evaluate({inc, own, 8080, "bookings", begin, end, verified, over, threshold});
    };
    unsigned passed = 0, failed = 0;
    const auto check = [&](const char* name, bool ok) {
        if (ok) { ++passed; } else { ++failed; std::cerr << name << "\n"; }
    };
    const auto running = process(ProcessState::Running);
    const auto exited = process(ProcessState::Exited);
    const auto a = http("a", 1, 503);
    const auto b = http("b", 2, 503);
    const auto healthy = http("c", 3, 200);
    auto ran = run(IncidentKind::ProcessExited, {exited});
    check("owned exit", ran.proposedAction == ActionId::StartStoppedOwnedTarget && ran.audit.matchedRuleId == "RS25-R1");
    ran = run(IncidentKind::HttpErrorResponse, {running, a, b});
    check("distinct errors", ran.proposedAction == ActionId::ForceStopOwnedTarget && ran.audit.evidenceRefs.size() == 3);
    ran = run(IncidentKind::DatabaseCheckFailed, {failDb});
    check("db failure no action", !ran.proposedAction && ran.audit.matchedRuleId == "RS25-R3");
    check("operator requested stop", !run(IncidentKind::ProcessExited, {process(ProcessState::Exited, true)}).proposedAction);
    check("transient", !run(IncidentKind::HttpErrorResponse, {running, a}).proposedAction);
    check("same response new ID", !run(IncidentKind::HttpErrorResponse, {running, a, http("b", 1, 503)}).proposedAction);
    check("same ID", !run(IncidentKind::HttpErrorResponse, {running, a, a}).proposedAction);
    check("healthy present", !run(IncidentKind::HttpErrorResponse, {running, a, b, healthy}).proposedAction);
    auto goodDb = failDb;
    std::get<DatabaseCheck>(goodDb.observation).integrity = CheckOutcome::Passed;
    const auto normal = run(IncidentKind::HttpErrorResponse, {running, healthy, goodDb});
    check("healthy backend requires no plan or match", !normal.proposedAction && !normal.audit.matchedRuleId);
    check("no observations cannot establish a process exit", !run(IncidentKind::ProcessExited, {}).proposedAction);
    for (const auto outcome : {HttpOutcome::ObservationLimitExceeded, HttpOutcome::Unsupported,
                               HttpOutcome::CaptureUncertain}) {
        auto ambiguous = http("c", 3, 503);
        std::get<HttpObservation>(ambiguous.observation).outcome = outcome;
        check("ambiguous extra observation blocks a plan",
              !run(IncidentKind::HttpErrorResponse, {running, a, b, ambiguous}).proposedAction);
    }
    auto uncertainCapture = b;
    std::get<HttpObservation>(uncertainCapture.observation).captureUncertain = true;
    check("uncertain capture flag overrides completed response",
          !run(IncidentKind::HttpErrorResponse, {running, a, uncertainCapture}).proposedAction);
    check("contradiction", !run(IncidentKind::ProcessExited, {exited, healthy}).proposedAction);
    check("missing process", !run(IncidentKind::HttpErrorResponse, {a, b}).proposedAction);
    check("snapshot only", !run(IncidentKind::HttpErrorResponse, {running, a, b}, {}).proposedAction);
    check("limit", !run(IncidentKind::HttpErrorResponse, {running, a, b}, {"a", "b"}, true).proposedAction);
    check("threshold 3", !run(IncidentKind::HttpErrorResponse, {running, a, b}, {"a", "b"}, false, 3).proposedAction);
    check("unknown", !run(IncidentKind::Unknown, {exited}).proposedAction);
    auto mixed = b;
    std::get<HttpObservation>(mixed.observation).ownerSnapshot->expectedTarget->generation = 2;
    check("mixed generation", !run(IncidentKind::HttpErrorResponse, {running, a, mixed}).proposedAction);
    auto incomplete = b;
    std::get<HttpObservation>(incomplete.observation).outcome = HttpOutcome::Incomplete;
    check("incomplete", !run(IncidentKind::HttpErrorResponse, {running, a, incomplete}).proposedAction);
    auto unsupported = b;
    std::get<HttpObservation>(unsupported.observation).method = HttpMethod::Unsupported;
    check("unsupported method cannot establish repetition",
          !run(IncidentKind::HttpErrorResponse, {running, a, unsupported}).proposedAction);
    auto delayed = b;
    auto& interval = std::get<HttpObservation>(delayed.observation).observedInterval;
    interval = std::chrono::milliseconds{2000};
    check("complete response at measured time bound", run(IncidentKind::HttpErrorResponse,
          {running, a, delayed}).proposedAction == ActionId::ForceStopOwnedTarget);
    interval = std::chrono::microseconds{2000001};
    check("time overrun even without upstream flag",
          !run(IncidentKind::HttpErrorResponse, {running, a, delayed}).proposedAction);
    interval = std::chrono::microseconds{-1};
    check("invalid duration cannot establish repetition",
          !run(IncidentKind::HttpErrorResponse, {running, a, delayed}).proposedAction);
    for (const auto outcome : {CheckOutcome::NotRun, CheckOutcome::Inconclusive}) {
        auto uncertain = failDb;
        std::get<DatabaseCheck>(uncertain.observation).integrity = outcome;
        check("uncertain database check leaves recovery blocked",
              !run(IncidentKind::ProcessExited, {exited, uncertain}).proposedAction);
    }
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
