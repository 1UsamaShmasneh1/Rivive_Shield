#include "p3_draft.hpp"

#include <map>
#include <set>
#include <tuple>

namespace rivive::p3_draft {

Result<DiagnosisResult> DiagnosticAgent::propose(const Incident& incident, const PlanId& newPlanId,
                                               Version newPlanRevision, UtcTime expiresAt) const {
    if (incident.status != IncidentStatus::Diagnosing || incident.id.empty() || !now_)
        return Error{ErrorCode::InvalidArgument, "Missing incident, diagnosis phase or clock."};
    if (incident.kind == IncidentKind::ProcessExited || incident.kind == IncidentKind::DatabaseCheckFailed)
        return Error{ErrorCode::Unsupported, "This diagnosis covers HTTP observations only."};

    // Match the state machine's unique evidence requirement. A repeated request
    // may have different observation IDs, but one ID cannot denote two rows.
    std::set<EvidenceId> recorded;
    for (const auto& item : incident.evidence) {
        const auto* http = std::get_if<HttpObservation>(&item.observation);
        if (item.id.empty() || !recorded.insert(item.id).second ||
            (item.kind == EvidenceKind::Http) != (http != nullptr) ||
            (http && item.observedAt != http->observedAt))
            return Error{ErrorCode::InvalidArgument, "Invalid HTTP evidence reference, type or timestamp."};
    }
    return evaluateCompiledRules(incident, newPlanId, newPlanRevision, expiresAt);
}

DiagnosisResult DiagnosticAgent::evaluateCompiledRules(const Incident& incident, const PlanId&,
                                                       Version, UtcTime) const {
    // Evidence alone supplies neither a verified owner nor authority to propose a stop.
    DiagnosisResult result{incident.kind, std::nullopt, {"RS25-P3-R2-v1", {}, {}, now_()},
                           "Rule-based HTTP diagnosis. "};
    std::map<std::tuple<std::string, std::uint16_t, std::string, std::uint16_t, std::uint64_t>,
             const HttpObservation*> requests;
    bool repeated = false;
    bool candidate = false;
    bool unsupported = false;
    for (const auto& item : incident.evidence) {
        result.audit.evidenceRefs.push_back(item.id);
        const auto* h = std::get_if<HttpObservation>(&item.observation);
        if (!h) continue;
        candidate |= h->ownerSnapshot.has_value();
        const auto& f = h->flow;
        if (f.clientAddress != "127.0.0.1" || f.serverAddress != "127.0.0.1" ||
            !f.clientPort || !f.serverPort || f.clientPort == f.serverPort || !h->requestOrdinal ||
            (h->method != HttpMethod::Get && h->method != HttpMethod::Post)) {
            unsupported = true;
            continue;
        }
        auto [it, inserted] = requests.try_emplace(
            std::make_tuple(f.clientAddress, f.clientPort, f.serverAddress, f.serverPort, h->requestOrdinal), h);
        if (inserted) continue;
        repeated = true;
        const auto* prior = it->second;
        if (prior && (prior->method != h->method || prior->outcome != h->outcome ||
                      prior->statusCode != h->statusCode || prior->captureUncertain != h->captureUncertain ||
                      prior->observedInterval != h->observedInterval))
            it->second = nullptr; // Conflicting descriptions of one request are not independent evidence.
    }

    // Group equal observations so that repeated traffic cannot grow the message per request.
    std::map<std::tuple<HttpMethod, HttpOutcome, unsigned>, std::size_t> counts;
    bool invalid = false;
    bool conflict = false;
    for (const auto& request : requests) {
        const auto* h = request.second;
        if (!h) {
            conflict = true;
            continue;
        }
        const unsigned status = h->statusCode.value_or(0);
        if ((h->statusCode && (status < 100 || status > 599)) ||
            (h->observedInterval && h->observedInterval->count() < 0)) {
            invalid = true;
            continue;
        }
        // RS-11 marks every non-complete outcome uncertain. Keep the recorded reason.
        auto outcome = h->outcome;
        if (outcome == HttpOutcome::Completed) {
            if (h->captureUncertain) outcome = HttpOutcome::CaptureUncertain;
            else if (h->observedInterval && *h->observedInterval > std::chrono::seconds{2})
                outcome = HttpOutcome::ObservationLimitExceeded;
            else if (!status) {
                invalid = true;
                continue;
            }
        }
        ++counts[{h->method, outcome,
                  outcome == HttpOutcome::Completed || outcome == HttpOutcome::Incomplete ? status : 0u}];
    }

    auto& summary = result.explanation;
    if (requests.empty() && !unsupported) summary += "No HTTP observations available. ";
    for (const auto& [key, count] : counts) {
        const auto& [method, outcome, status] = key;
        summary += std::to_string(count) + (method == HttpMethod::Get ? " GET " : " POST ");
        switch (outcome) {
        case HttpOutcome::Completed:
            summary += "complete HTTP " + std::to_string(status);
            if (status >= 500) summary += " (observed server error)";
            if (status == 200) summary += " (success for this request only)";
            break;
        case HttpOutcome::Incomplete:
            summary += "incomplete response";
            if (status) summary += " with recorded status " + std::to_string(status);
            summary += " (completion and success unconfirmed)";
            break;
        case HttpOutcome::ObservationLimitExceeded:
            summary += "observation limit reached (no complete response confirmed within bounds)";
            break;
        case HttpOutcome::Unsupported:
            summary += "unsupported HTTP exchange (inconclusive)";
            break;
        case HttpOutcome::CaptureUncertain:
            summary += "uncertain capture (data may be missing, response unconfirmed)";
            break;
        default:
            summary += "unrecognized observation (inconclusive)";
            break;
        }
        summary += ". ";
    }
    if (unsupported) summary += "Unsupported flow, method or request identity. ";
    if (invalid) summary += "Missing or invalid HTTP status or duration, inconclusive. ";
    if (repeated) summary += "Repeated observations of one request count at most once. ";
    if (conflict) summary += "Conflicting observations of the same request are inconclusive. ";
    if (candidate) summary += "Connection snapshots alone do not establish ownership. ";
    summary += "HTTP evidence establishes neither a crash nor a root cause. No repair proposed.";
    return result;
}

} // namespace rivive::p3_draft
