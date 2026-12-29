#include "CompiledRuleCatalogue.h"

#include <algorithm>
#include <set>
#include <tuple>

namespace rivive::rs25 {
namespace {
using namespace p3_draft;
bool sameProcess(const ProcessIdentity& a, const ProcessIdentity& b) {
    return std::tie(a.controllerSessionId, a.generation, a.processId, a.creationToken) ==
           std::tie(b.controllerSessionId, b.generation, b.processId, b.creationToken);
}
auto flowKey(const FlowKey& f) {
    return std::tie(f.clientAddress, f.clientPort, f.serverAddress, f.serverPort);
}
bool loopback(const std::string& address) { return address == "127.0.0.1"; }
}

Decision evaluate(const Input& in) {
    Decision result{{"RS25-P3-R2-v1", std::nullopt, {}, in.now}, std::nullopt};
    if (in.observationLimitExceeded || in.incident.status != IncidentStatus::Diagnosing ||
        in.windowStart >= in.now || in.owned.controllerSessionId.empty() || in.owned.generation == 0 ||
        in.owned.processId == 0 || in.owned.creationToken.empty() || in.loopbackPort == 0)
        return result;
    using Request = std::tuple<std::string, std::uint16_t, std::string, std::uint16_t, std::uint64_t>;
    std::set<EvidenceId> ids;
    std::set<Request> requests;
    std::vector<EvidenceId> errors;
    std::optional<EvidenceId> process, dbFailure;
    std::optional<ProcessState> state;
    bool healthyHttp = false;
    const auto within = [&](UtcTime t) { return in.windowStart <= t && t <= in.now; };
    for (const auto& ev : in.incident.evidence) {
        if (ev.id.empty() || !within(ev.observedAt)) return result;
        if (!ids.insert(ev.id).second) return result;
        result.audit.evidenceRefs.push_back(ev.id);
    }
    for (const auto& ev : in.incident.evidence) {
        switch (ev.kind) {
        case EvidenceKind::Process: {
            const auto* p = std::get_if<ProcessObservation>(&ev.observation);
            if (!p || !sameProcess(in.owned, p->identity) || !within(p->observedAt) ||
                p->controllerRequestedStop || (state && *state != p->state) ||
                (p->state != ProcessState::Running && p->state != ProcessState::Exited))
                return result;
            state = p->state;
            if (!process) process = ev.id;
            break;
        }
        case EvidenceKind::Http: {
            const auto* h = std::get_if<HttpObservation>(&ev.observation);
            if (!h || !within(h->observedAt) || h->outcome != HttpOutcome::Completed ||
                (h->method != HttpMethod::Get && h->method != HttpMethod::Post) ||
                (h->observedInterval && (h->observedInterval->count() < 0 ||
                                         *h->observedInterval > std::chrono::milliseconds{2000})) ||
                h->captureUncertain || !h->statusCode || h->requestOrdinal == 0 ||
                *h->statusCode < 100 || *h->statusCode > 599 ||
                h->flow.serverPort != in.loopbackPort || !loopback(h->flow.clientAddress) ||
                !loopback(h->flow.serverAddress) || !h->ownerSnapshot ||
                h->ownerSnapshot->attribution != Attribution::SnapshotCandidate ||
                !h->ownerSnapshot->expectedTarget ||
                !sameProcess(*h->ownerSnapshot->expectedTarget, in.owned) ||
                flowKey(h->ownerSnapshot->flow) != flowKey(h->flow) ||
                !within(h->ownerSnapshot->queryStartedAt) || !within(h->ownerSnapshot->queryFinishedAt) ||
                h->ownerSnapshot->queryFinishedAt < h->ownerSnapshot->queryStartedAt ||
                std::find(in.independentlyAttributedHttp.begin(), in.independentlyAttributedHttp.end(),
                          ev.id) == in.independentlyAttributedHttp.end())
                return result;
            const Request key = std::tuple_cat(flowKey(h->flow), std::make_tuple(h->requestOrdinal));
            if (!requests.insert(key).second) return result;
            healthyHttp = healthyHttp || (*h->statusCode >= 200 && *h->statusCode < 300);
            if (*h->statusCode >= 500) errors.push_back(ev.id);
            break;
        }
        case EvidenceKind::Database: {
            const auto* db = std::get_if<DatabaseCheck>(&ev.observation);
            if (!db || in.configuredDatabaseKey.empty() || db->configuredDatabaseKey != in.configuredDatabaseKey ||
                !sameProcess(db->checkedGeneration, in.owned) || !within(db->checkedAt))
                return result;
            if (db->integrity == CheckOutcome::Failed || db->foreignKeys == CheckOutcome::Failed) {
                if (!dbFailure) dbFailure = ev.id;
            } else if (db->integrity != CheckOutcome::Passed || db->foreignKeys != CheckOutcome::Passed) {
                return result;
            }
            break;
        }
        default: return result;
        }
    }
    switch (in.incident.kind) {
    case IncidentKind::ProcessExited:
        if (state == ProcessState::Exited && !healthyHttp && !dbFailure) {
            result.audit.matchedRuleId = "RS25-R1";
            result.audit.evidenceRefs = {*process};
            result.proposedAction = ActionId::StartStoppedOwnedTarget;
        }
        break;
    case IncidentKind::HttpErrorResponse:
        if (state == ProcessState::Running && !healthyHttp && !dbFailure &&
            in.repeatedErrorThreshold >= 2 && errors.size() >= in.repeatedErrorThreshold) {
            result.audit.matchedRuleId = "RS25-R2";
            result.audit.evidenceRefs = {*process};
            result.audit.evidenceRefs.insert(result.audit.evidenceRefs.end(), errors.begin(), errors.end());
            result.proposedAction = ActionId::ForceStopOwnedTarget;
        }
        break;
    case IncidentKind::DatabaseCheckFailed:
        if (dbFailure) {
            result.audit.matchedRuleId = "RS25-R3";
            result.audit.evidenceRefs = {*dbFailure};
        }
        break;
    default: break;
    }
    return result;
}

} // namespace rivive::rs25
