# RS-25: Deterministic Diagnosis & Recovery Rule Catalogue (P3-R2 Baseline)

- **Card:** RS-25 Prepare predefined diagnosis and recovery rules
- **Owner:** Shehab Shehab
- **Reviewer:** Yazan Ganem
- **Contract Baseline:** P3-R2 (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp`)
- **Consumed By:** `DiagnosticAgent::propose` / `DiagnosticAgent::evaluateCompiledRules` and `RuleAudit` (`RS-12`)

---

**Review status:** Design proposal; implementation and Windows x64 execution are not claimed. Preserve the reviewed P3-R2 declarations. The proposed transitions below require the exact RS-06 state-contract review before integration.

## 1. Contract & Safety Boundaries
- **Compiled-in deterministic rules only:** No external AI provider, local LLM, runtime rule script, or invented SQL rule engine.
- **Allowed `RepairPlan` actions (`ActionId`):**
  1. `ActionId::StartStoppedOwnedTarget`
  2. `ActionId::ForceStopOwnedTarget`
- **Forbidden actions:** Booking restoration, booking cancellation, unowned process termination, or automatic start after a force-stop without independent SQLite verification and a **new** explicit operator `Approval`.
- **Approved 9 `IncidentStatus` states:**
  `Detected`, `Diagnosing`, `AwaitingApproval`, `Executing`, `Verifying`, `Recovered`, `Declined`, `Unresolved`, `NeedsReview`.
- **Single-incident & serialization invariant:** Maintain at most one active incident per managed target, aggregate observations with provenance, and never close an incident with unresolved side effects.

---

## 2. Deterministic Rule Definitions

| Rule ID | `IncidentKind` | Required Evidence (`EvidenceKind` & Provenance) | Strict Exclusions | Bounded `RepairPlan` Proposal |
| :--- | :--- | :--- | :--- | :--- |
| **RS25-R1** | `ProcessExited` | `EvidenceKind::Process` showing the owned target (`ProcessState::Exited`) with valid `ProcessIdentity` provenance matching `TargetConfiguration`. | Process is `Running` or `NotStarted`; operator-initiated stop; unowned PID; stale or missing observation; time/size limit exceeded. | `ActionId::StartStoppedOwnedTarget` (single bounded start; requires explicit operator `Approval` before execution). |
| **RS25-R2** | `HttpErrorResponse` | `EvidenceKind::Http`: repeated, **distinct** `HttpOutcome::Completed` HTTP 5xx observations on the configured `loopbackPort`, attributed to the same owned process generation within the bounded observation window; `EvidenceKind::Process` independently establishes `ProcessState::Running` and ownership. | A single 5xx or duplicate evidence does not establish repetition. Exclude stale or uncertain attribution, mixed generations, incomplete/limit-exceeded observations, and a healthy 2xx in the qualifying evidence. Do not infer a hung process or a root cause from status codes. | Propose only `ActionId::ForceStopOwnedTarget`, bound to the exact owned generation. No dispatch without explicit approval. A later start requires the separate workflow below. |
| **RS25-R3** | `DatabaseCheckFailed` | `EvidenceKind::Database` where `DatabaseCheck` reports `CheckOutcome::Failed` on an owned `configuredDatabaseKey` with confirmed provenance. | Unowned database path; `CheckOutcome::Passed`; `CheckOutcome::Inconclusive` or `NotRun`; any booking data modification/cancellation. | No automatic destructive repair (`std::nullopt` plan); flags the needs-review condition for operator inspection; the rule does not itself authorize a state change. |


**RS25-R2 repetition:** A single observation is never sufficient. The matrix uses two distinct completed `503` responses as the minimal repeated fixture; if project review sets a higher threshold, use that threshold for the positive fixture. Window and measured limits remain the approved RS-06/RS-07 values; this catalogue introduces no new configuration fields.

---

## 3. Safe No-Match & Inconclusive Evidence Policy

| Input / Evidence Condition | `DiagnosisResult.proposedPlan` | Target `IncidentStatus` | `RuleAudit` Recording |
| :--- | :--- | :--- | :--- |
| **Healthy inputs** (`ProcessState::Running`, HTTP 200, `CheckOutcome::Passed`) | `std::nullopt` (None) | No repair authorized | `matchedRuleId = std::nullopt`, `rulesetVersion` recorded |
| **Missing / incomplete evidence** (`HttpOutcome::Incomplete`, `ProcessState::Unknown`, `Attribution::Unknown`) | `std::nullopt` (None) | No new transition from evidence alone | `matchedRuleId = std::nullopt`, `evidenceRefs` logged |
| **Time / size limit exceeded** (`IncidentKind::ObservationLimitExceeded`, `HttpOutcome::ObservationLimitExceeded`) | `std::nullopt` (None) — treated as inconclusive, never automatic termination authority | No new transition from evidence alone | `matchedRuleId = std::nullopt`, `evidenceRefs` logged |
| **Contradictory evidence** (e.g., `ProcessState::Exited` alongside `HttpOutcome::Completed` 200 OK on same target) | `std::nullopt` (None) | No new transition from evidence alone | `matchedRuleId = std::nullopt`, `evidenceRefs` logged |
| **Unsupported fault (`IncidentKind::Unknown`)** | `std::nullopt` (None) | `Unresolved` only through guarded `NoPlan`; otherwise no new transition | `matchedRuleId = std::nullopt`, `evidenceRefs` logged |

---

## 4. Force-Stop & Recovery State Sequence
1. `Detected` $\rightarrow$ `Diagnosing` (`DiagnosticAgent::propose` evaluates compiled rules and emits `RuleAudit`).
2. If a bounded plan is proposed (`StartStoppedOwnedTarget` or `ForceStopOwnedTarget`): `Diagnosing` $\rightarrow$ `AwaitingApproval`.
   - If operator rejects (`ApprovalDecision::Reject`): `AwaitingApproval` $\rightarrow$ `Declined`.
   - A matching approval alone is not dispatch. The one confirmed durable claim moves `AwaitingApproval` → `Executing`. `StartConfirmed` may then move to `Verifying`; `StopConfirmed` instead moves to `NeedsReview`.
3. **Force-stop rule (`ActionId::ForceStopOwnedTarget`):**
   - Require a force-stop approval for the exact plan and owned process generation. Once the stop is confirmed, record `Executing` → `NeedsReview` (`StopConfirmed`). A confirmed stop is not recovery. Keep the existing incident open; never create a concurrent incident for the same target.
   - Run a fresh, independent read-only SQLite verification after all possible writers are confirmed stopped. Require a `DatabaseCheck` for the target's `configuredDatabaseKey` and the stopped `ProcessIdentity` via `checkedGeneration`, with `integrity == Passed`, `foreignKeys == Passed`, and `writersConfirmedStopped == true`. No CREATE, repair SQL, or sidecar deletion.
   - Only after those conditions pass, issue a distinct `StartStoppedOwnedTarget` proposal with its own plan identity/revision. Use the proposed `StartPlanReady` edge from `NeedsReview` to `AwaitingApproval` only when the owned target is still stopped, the exact check passed, the new plan is persisted, and no uncertain effect or in-flight dispatch remains. Require a fresh approval; the force-stop approval never authorizes starting. `Recovered` is possible only after the start and independent later functional evidence from the new process.
   - If verification fails, is inconclusive, is not run, or refers to the wrong database or stopped generation, keep the target stopped and do not propose or dispatch a start. Keep the confirmed-stop incident in `NeedsReview`; an invalid check is not a closure event. Do not change state or claim recovery without a matching durable transition.

## 5. RS-06 traceability (design mapping, not contract freeze)
Use the [canonical proposed RS-06 table](Rivive_Shield_UML_Proposal_P3/schemas/state_policy_proposed.json); RS-25 does not extend or duplicate its 24 edges. In particular, `AppendObservation` never authorizes action or changes current status. In `Diagnosing`, `NoPlan` reaches `Unresolved` only when there is no dispatch in flight or uncertain effect. A diagnosis note calling for review is not by itself an event to put the incident in `NeedsReview`. An unlisted transition, stale approval, uncertain commit, or unresolved claim is not a new action or permission for replay. Closing a case is not a way to bypass the existing active incident.
