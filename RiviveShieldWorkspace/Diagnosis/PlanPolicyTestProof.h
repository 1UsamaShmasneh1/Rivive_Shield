#pragma once
#include "p3_draft.hpp"

namespace rs13_test {
namespace p3 = rivive::p3_draft;

inline void supplyProof(p3::Incident& incident, p3::RepairPlan& plan, std::uint16_t port) {
    const auto at = plan.createdAt;
    const p3::FlowKey flow{"127.0.0.1", 54000, "127.0.0.1", port};
    const auto response = [&](const char* id, std::uint64_t ordinal) {
        return p3::Evidence{id, at, p3::EvidenceKind::Http, p3::HttpObservation{
            flow, ordinal, p3::HttpMethod::Get, p3::HttpOutcome::Completed, 503u,
            std::chrono::milliseconds{25}, at, false,
            p3::ConnectionSnapshot{flow, at, at, plan.expectedProcess, p3::Attribution::SnapshotCandidate}}};
    };
    incident.kind = p3::IncidentKind::HttpErrorResponse;
    incident.detectedAt = at;
    incident.evidence = {response("first", 1), {"running", at, p3::EvidenceKind::Process,
        p3::ProcessObservation{plan.expectedProcess, p3::ProcessState::Running, at, {}, false}},
        response("second", 2)};
    plan.evidenceRefs = {"running", "first", "second"};
    plan.explanation = "Repeated complete 503 responses on the owned process";
}
} // namespace rs13_test
