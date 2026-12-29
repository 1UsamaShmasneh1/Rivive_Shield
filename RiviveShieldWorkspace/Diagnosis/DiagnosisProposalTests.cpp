#include "DiagnosisProposal.h"
#include <iostream>

using namespace rivive::p3_draft;
int main() {
    const UtcTime now{std::chrono::milliseconds{300}};
    const UtcTime begin{std::chrono::milliseconds{100}};
    const UtcTime at{std::chrono::milliseconds{200}};
    const UtcTime expiry{std::chrono::milliseconds{500}};
    const ProcessIdentity owned{"session-a", 3, 215, "test-creation"};
    const std::vector<EvidenceId> knownHttp{};
    Incident incident{"diagnosis-1", 1, IncidentStatus::Diagnosing, IncidentKind::ProcessExited,
        at, {Evidence{"exit", at, EvidenceKind::Process,
                ProcessObservation{owned, ProcessState::Exited, at, {}, false}}}, {}, {}, {}};
    const rivive::rs25::Input input{incident, owned, 8080, "synthetic-db", begin, now, knownHttp, false, 2};
    unsigned failed = 0, passed = 0, calls = 0;
    const auto check = [&](const char* name, bool good) {
        if (good) ++passed;
        else { ++failed; std::cerr << name << "\n"; }
    };
    const auto accepted = [&](const RepairPlan& p, const Incident& i, UtcTime readNow) -> Status {
        ++calls;
        if (p.expectedProcess.generation != owned.generation || p.expectedProcess.creationToken != owned.creationToken ||
            p.incidentId != i.id || p.evidenceRefs != std::vector<EvidenceId>{"exit"} || readNow != now)
            return Error{ErrorCode::InvalidArgument, "Invalid synthetic contract."};
        return std::monostate{};
    };
    const auto call = [&](const PlanId& id, Version v, UtcTime exp, const rivive::rs25::ValidatePlan& validator) {
        return rivive::rs25::buildProposal(input, id, v, exp, validator);
    };
    auto result = call("new", 1, expiry, accepted);
    const auto* value = std::get_if<DiagnosisResult>(&result);
    check("typed guarded proposal", value && value->proposedPlan &&
        value->proposedPlan->action == ActionId::StartStoppedOwnedTarget &&
        value->proposedPlan->expiresAt == expiry && value->audit.matchedRuleId == "RS25-R1" && calls == 1);
    check("read-only proposal", incident.status == IncidentStatus::Diagnosing &&
        incident.revision == 1 && incident.plans.empty() && incident.approvals.empty());
    result = call("expired", 1, now, accepted);
    check("expired before policy", std::holds_alternative<Error>(result) && calls == 1);
    result = call("zero-revision", 0, expiry, accepted);
    check("zero revision", std::holds_alternative<Error>(result) && calls == 1);
    result = call("no-policy", 1, expiry, {});
    check("no policy", std::holds_alternative<Error>(result));
    result = call("rejected", 1, expiry, [](const RepairPlan&, const Incident&, UtcTime) -> Status {
        return Error{ErrorCode::NotOwner, "No owned target."};
    });
    auto* err = std::get_if<Error>(&result);
    check("authoritative refusal preserved", err && err->code == ErrorCode::NotOwner);
    incident.plans.push_back(RepairPlan{"duplicate", incident.id, 1, ActionId::StartStoppedOwnedTarget,
        owned, {"exit"}, at, expiry, "old"});
    result = call("duplicate", 2, expiry, accepted);
    err = std::get_if<Error>(&result);
    check("no reused plan identity", err && err->code == ErrorCode::Conflict && calls == 1);
    incident.evidence.clear();
    result = call("no-evidence", 1, expiry, accepted);
    value = std::get_if<DiagnosisResult>(&result);
    check("insufficient evidence returns no plan", value && !value->proposedPlan && calls == 1);
    incident.status = IncidentStatus::AwaitingApproval;
    result = call("wrong-state", 1, expiry, accepted);
    check("plan not rebuilt outside diagnosis", std::holds_alternative<Error>(result) && calls == 1);
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
