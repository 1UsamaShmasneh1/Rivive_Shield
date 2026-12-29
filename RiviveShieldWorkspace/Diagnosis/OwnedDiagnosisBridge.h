#pragma once
#include "DiagnosisProposal.h"

namespace rivive::rs25 {

class OwnedDiagnosisBridge {
public:
    OwnedDiagnosisBridge(p3_draft::OwnedDemoProcess& processOwner,
                         const p3_draft::ConnectionObserver& connectionObserver,
                         const p3_draft::PlanPolicy& policy);

    OwnedDiagnosisBridge(const OwnedDiagnosisBridge&) = delete;
    OwnedDiagnosisBridge& operator=(const OwnedDiagnosisBridge&) = delete;

    p3_draft::Result<p3_draft::DiagnosisResult> diagnoseAndPropose(
        const p3_draft::Incident& incident, std::uint16_t loopbackPort,
        const std::string& configuredDatabaseKey, p3_draft::UtcTime windowStart,
        p3_draft::UtcTime now, bool observationLimitExceeded,
        std::size_t repeatedErrorThreshold, const p3_draft::PlanId& newPlanId,
        p3_draft::Version newPlanRevision, p3_draft::UtcTime expiresAt);

    p3_draft::Result<p3_draft::RepairPlan> proposePostStopStart(
        const p3_draft::Incident& incident, const p3_draft::ProcessIdentity& stoppedGeneration,
        const std::string& configuredDatabaseKey, const p3_draft::DatabaseCheck& freshDbCheck,
        bool allPossibleWritersStopped, p3_draft::UtcTime windowStart, p3_draft::UtcTime now,
        const p3_draft::PlanId& newStartPlanId, p3_draft::Version newPlanRevision,
        p3_draft::UtcTime expiresAt);

private:
    p3_draft::OwnedDemoProcess& processOwner_;
    const p3_draft::ConnectionObserver& connectionObserver_;
    const p3_draft::PlanPolicy& policy_;
};

} // namespace rivive::rs25
