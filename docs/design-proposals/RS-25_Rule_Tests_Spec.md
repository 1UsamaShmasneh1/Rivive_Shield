# RS-25: Positive & Negative Rule Verification Matrix (P3-R2 Contracts)

- **Target Component:** `DiagnosticAgent::propose` (`RS-12`) consuming `RS-25_Rule_Catalogue.md`
- **Contract Header:** `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp`

- **Execution status:** **Planned / Not Run** on Windows x64. The table specifies expected evidence and results, not a runtime report.

---

## 1. Positive Test Cases (Expected Rule Match & Bounded `RepairPlan`)

| Test ID | Scenario | Input `Incident` & `Evidence` | Expected `DiagnosisResult` | Expected `IncidentStatus` & `RuleAudit` |
| :--- | :--- | :--- | :--- | :--- |
| **TC-RS25-P01** | Owned target unexpected exit (`RS25-R1`) | `kind = IncidentKind::ProcessExited`; `EvidenceKind::Process` (`ProcessState::Exited`, valid `ProcessIdentity` matching `TargetConfiguration`). | `proposedPlan.has_value() == true`; `action == ActionId::StartStoppedOwnedTarget`; `expectedProcess` matches target. | Next state: `IncidentStatus::AwaitingApproval`; `audit.matchedRuleId == "RS25-R1"`; `audit.evidenceRefs` non-empty. |
| **TC-RS25-P02** | Repeated completed 503 responses from the owned running target (`RS25-R2`) | In one approved bounded window, record two distinct completed `503` observations (or the higher reviewed repetition threshold), on the configured `loopbackPort`, with valid attribution to the same owned running process generation. No healthy/contradictory evidence. | `proposedPlan` is `ForceStopOwnedTarget`, bound to that generation; exactly one proposal, zero dispatches without explicit approval. No root-cause inference. | `AwaitingApproval`; `audit.matchedRuleId == "RS25-R2"`; evidence references include the distinct HTTP observations and ownership proof. Compare with `TC-RS25-N09`. |
| **TC-RS25-P03** | Confirmed force-stop, independent SQLite verification, separate start approval | Approve and confirm the exact force-stop plan for the owned generation. Assert `NeedsReview` after verified stop. After all writers are confirmed stopped, run read-only SQLite verification on the configured DB. Require matching `configuredDatabaseKey` and `checkedGeneration`, both checks `Passed`, and `writersConfirmedStopped == true`. | Only then propose a distinct `StartStoppedOwnedTarget` plan. Assert that no start occurs while the new approval is absent or when the old force-stop approval is offered. | Existing incident: `Executing` → `NeedsReview` on `StopConfirmed`; `StartPlanReady` → `AwaitingApproval` only after the check, persisted new plan and no unresolved effect/in-flight dispatch. `Recovered` only after the fresh approval/confirmed claim, `StartConfirmed` (to `Verifying`), independent later functional evidence, and a confirmed verification commit. No concurrent incident. |

---

## 2. Negative & Safety Boundary Test Cases (Expected Safe No-Match)

| Test ID | Scenario | Input `Incident` & `Evidence` | Expected `DiagnosisResult` | Expected `IncidentStatus` & `RuleAudit` |
| :--- | :--- | :--- | :--- | :--- |
| **TC-RS25-N01** | Healthy target state | `ProcessState::Running`, HTTP 200 OK, `DatabaseCheck` `Passed`. | `proposedPlan == std::nullopt` (no repair authorized). | No active recovery; `audit.matchedRuleId == std::nullopt`. |
| **TC-RS25-N02** | HTTP symptom with unknown process ownership | `kind = IncidentKind::HttpErrorResponse`; `EvidenceKind::Http` present, but `Attribution::Unknown` / missing `ProcessObservation`. | `proposedPlan == std::nullopt` (HTTP-only symptom cannot authorize force-stop). | No state change from evidence alone; `audit.matchedRuleId == std::nullopt`. |
| **TC-RS25-N03** | Observation size/time limit exceeded | `kind = IncidentKind::ObservationLimitExceeded` or `HttpOutcome::ObservationLimitExceeded`. | `proposedPlan == std::nullopt` (limit exceeded is inconclusive, never termination authority). | No state change from evidence alone; `audit.matchedRuleId == std::nullopt`. |
| **TC-RS25-N04** | Incomplete or missing evidence | `HttpOutcome::Incomplete` or empty `incident.evidence`. | `proposedPlan == std::nullopt`. | No state change from evidence alone; `audit.matchedRuleId == std::nullopt`. |
| **TC-RS25-N05** | Contradictory evidence | `EvidenceKind::Process` (`ProcessState::Exited`) + `EvidenceKind::Http` (`HttpOutcome::Completed`, 200 OK) for same target. | `proposedPlan == std::nullopt`. | No state change from evidence alone; `audit.matchedRuleId == std::nullopt`. |
| **TC-RS25-N06** | Database check failure (`RS25-R3`) | `kind = IncidentKind::DatabaseCheckFailed`; `DatabaseCheck` (`integrity == Failed`). | `proposedPlan == std::nullopt` (no auto-overwrite, no booking restore/cancel). | No state change from evidence alone; `audit.matchedRuleId == "RS25-R3"`. |
| **TC-RS25-N07** | Failed or ineligible SQLite evidence after confirmed force-stop | Repeat with `Failed`, `Inconclusive`, `NotRun`, a possible remaining writer, wrong `configuredDatabaseKey`, and a stale/different `checkedGeneration` even if the check says `Passed`. | `proposedPlan == std::nullopt`; no start requested, approved, or dispatched. | Target stays stopped in `NeedsReview`; a failed or mismatched check does not permit closing the incident. |
| **TC-RS25-N08** | Unsupported fault kind | `kind = IncidentKind::Unknown`. | `proposedPlan == std::nullopt`. | `Unresolved` only for guarded `NoPlan`; otherwise no state change. `audit.matchedRuleId == std::nullopt`. |
| **TC-RS25-N09** | One transient 503, or two copies of one observation | Use the P02 ownership, port and observation-window fixture, but provide only one completed `503`, then repeat with the same observation duplicated. | `proposedPlan == std::nullopt` for both variants; no force-stop is authorized or dispatched. | `audit.matchedRuleId == std::nullopt`; record insufficient repetition. |
