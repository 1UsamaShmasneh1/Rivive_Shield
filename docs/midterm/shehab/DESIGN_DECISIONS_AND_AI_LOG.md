# Midterm Deliverable: Design Decisions, Alternatives & AI-Use Record

- **Owner:** Shehab Shehab
- **Reviewer:** Usama Shamasneh
- **Contract Baseline:** Approved P3-R2 (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp` and `BEHAVIOR_AND_GATES.md`)
- **Scope Note:** Design-time documentation and historical evidence preservation for the Midterm submission. No unexecuted runtime tests or unverified implementation claims are made.

---

## 1. Architectural Design Decisions & Alternative Comparison

### Central Component Under Evaluation: Diagnostic & Recovery Decision Engine (`DiagnosticAgent`)

To satisfy Rivive Shield's reliability, auditability, and safety invariants under the P3-R2 contract (`p3_draft.hpp`), two credible architectural alternatives were evaluated for the central fault-diagnosis and recovery-planning component:

- **Option A (Approved Design): Compiled Deterministic Rule Evaluation (`DiagnosticAgent::evaluateCompiledRules` + `PlanPolicy`)**
  Typed evidence (`ProcessObservation`, `HttpObservation`, `DatabaseCheck`) is evaluated against versioned, compiled-in C++ rules (`RuleAudit::rulesetVersion`), emitting bounded `RepairPlan` proposals (`StartStoppedOwnedTarget` or `ForceStopOwnedTarget`) gated by explicit operator `Approval`.
- **Option B (Rejected Alternative): Runtime LLM / External AI-Assisted Diagnostic Engine**
  Collected incident observations and logs are serialized and sent to a local or cloud LLM endpoint at runtime to infer root causes and dynamically synthesize recovery actions.

### Consistent Criteria Comparison

| Evaluation Criterion | Option A: Compiled Deterministic Rule Engine (Approved) | Option B: Runtime LLM / External AI Diagnostic Engine (Rejected) |
| :--- | :--- | :--- |
| **Determinism & Auditability** | **High.** Identical `Incident` evidence always produces the exact same `DiagnosisResult` and `RuleAudit` (`matchedRuleId`, `rulesetVersion`, `evidenceRefs`). | **Low.** Probabilistic token generation can yield inconsistent plans across identical inputs and complicates strict audit trails. |
| **Safety & Boundary Enforcement** | **Strict.** Enforces compile-time `ActionId` bounds, strict target ownership (`ProcessIdentity`), and mandatory operator `Approval::matches` gates; escalates inconclusive inputs to `NeedsReview`. | **Risk-Prone.** Susceptible to hallucinated commands, unowned PID targeting, or bypassing multi-step verification gates (`DatabaseCheck` before restart). |
| **Offline & Zero-Cost Operation** | **Guaranteed.** Runs 100% locally in native C++ with zero network dependencies, API keys, or paid subscriptions. | **Degraded / Costly.** Requires external API connectivity (violating offline resilience) or heavy local GPU/RAM overhead and recurring token costs. |
| **Latency & Failure Recovery Speed** | **Sub-millisecond.** Immediate rule evaluation during active service outages without network timeouts. | **High Latency (seconds).** Inference delays and network timeouts risk compounding downtime during critical loopback failures. |
| **Extensibility & Rule Updates** | **Controlled (Trade-off).** Adding new fault patterns requires C++ code changes, peer review, and recompilation. | **Flexible.** Can adapt to novel or unstructured log descriptions via prompt updates without recompilation. |

### Selection Justification
**Option A** was selected because Rivive Shield is a safety-critical local supervision and recovery supervisor where false-positive process termination or unverified SQLite writes can corrupt active booking state. Option A guarantees deterministic, zero-cost, offline execution and strict adherence to P3-R2 operator-approval gates, accepting the trade-off that novel/ambiguous faults are safely escalated to `IncidentStatus::NeedsReview` rather than handled autonomously.

---

## 2. Design Pattern Analysis (Approved P3-R2 Architecture)

### 2.1 Repository Pattern (`BookingService → BookingRepository ← SqliteBookingRepository`)
- **Where It Applies:** In the booking backend (`p3_draft.hpp`), `BookingService` depends solely on the abstract `BookingRepository` interface (`listRooms`, `snapshot`, `createIfAvailable`), while `SqliteBookingRepository` encapsulates the concrete SQLite persistence (`sqlite3*`, `SqliteConfiguration`, and mutex synchronization).
- **Justification & Trade-Offs:**
  - *Benefits (Storage Decoupling & Testability):* Isolates booking validation and interval-overlap rules (`BookingService::validate`, `overlaps`) from SQLite connection lifecycle, schema setup modes (`OpenExisting` vs. `InitializeNew`), and database-specific error mapping (`ErrorCode`).
  - *Costs / Trade-Offs (Contract & Transaction Discipline):* Requires maintaining a strict, narrow repository boundary (no generic SQL execution or cancel/repair calls) and pushing atomic deduplication and overlap enforcement into a single write transaction (`SqliteBookingRepository::createIfAvailable`) with explicit rollback handling rather than splitting checks across service calls.

### 2.2 Explicit Finite State Machine & Compiled Deterministic Rule Evaluation
- **Where It Applies:**
  - **Explicit Finite State Machine (`IncidentStateMachine`):** Incident lifecycle governance in `p3_draft.hpp` is modeled as an explicit finite state machine (`IncidentStateMachine::apply`) over nine approved states (`Detected`, `Diagnosing`, `AwaitingApproval`, `Executing`, `Verifying`, `Recovered`, `Declined`, `Unresolved`, `NeedsReview`) rather than a polymorphic GoF State hierarchy.
  - **Deterministic Rule Evaluation (`DiagnosticAgent`):** `DiagnosticAgent::propose` serves as the public entry point and delegates to the private helper `DiagnosticAgent::evaluateCompiledRules` alongside `PlanPolicy` to evaluate typed evidence (`ProcessObservation`, `HttpObservation`, `DatabaseCheck`) against compiled, versioned rules (`RuleAudit::rulesetVersion`). *(Note: This describes the approved P3-R2 design specification; RS-25 rule content and runtime implementation remain under review/verification and are not claimed as completed).*
- **Justification & Trade-Offs:**
  - *Benefits:* Guarantees deterministic, auditable transitions (`RuleAudit`) with zero runtime AI dependencies, strict operator approval gates (`Approval::matches`), and safe escalation to `NeedsReview` whenever evidence is incomplete, contradictory, or HTTP-only.
  - *Costs / Trade-Offs:* Novel or ambiguous faults cannot be resolved automatically, and adding or updating diagnostic rules requires code review and recompilation rather than dynamic runtime rule loading.

---

## 3. Team AI-Use Record (Consolidated Log — All 6 Members)

### 3.1 Samy (Requirements, User Stories & `UC-01`)
- **AI Tool & Model:** ChatGPT (OpenAI) — `GPT-6` and `GPT-6.2` (any other unrecorded session versions: **Unverified / غير موثّقة**).
- **Input Classification:** Internal team project materials (project specifications, P3-R2 contracts, Trello card content) and fictitious test scenarios/examples (no private chats or sensitive/personal data attached).
- **Outputs & Linked Artifacts:** Assisted in drafting Requirements, User Stories (`US-01` to `US-03`), Acceptance Criteria, `UC-01` (main and alternative flows), Use Case Diagrams (`SVG` and `DOT`), and team alignment checks, merged under `docs/midterm/samy` via **PR #10** at approved commit `7f4ef9686478014bd23a65a7564ce7b0229b5c1f`.
- **Human Review & Verification Evidence:** Personally reviewed and edited the wording of all user stories, acceptance criteria, and main/alternative flows; corrected the Trello link and diagram formatting; cross-checked requirements against the approved P3 contract (`2f9267f`) with Rawaa. No new runtime tests were executed, and no unexecuted test results were claimed.

### 3.2 Usama Shamasneh (`RS-07` Item 5)
- **AI Tool & Model:** ChatGPT (OpenAI) — Model version: **Unverified / غير موثّقة**.
- **Input Classification:** **Unverified / غير موثّقة** (not explicitly classified in disclosure; no private chats or sensitive data attached).
- **Outputs & Linked Artifacts:** Assisted in preparing Windows test commands and interpreting outputs for `RS-07` Item 5 (linked repository commit/PR artifact for `RS-07` Item 5: **Unverified / غير موثّقة**).
- **Human Review & Verification Evidence:** Executed test steps locally and personally verified PowerShell outputs: `10/10` attempts passed for `Complete`, `Delayed Split`, and `Incomplete` (where pass means no complete response was recorded). The `32 KiB` attempt that stalled at `WAIT_READY` was explicitly recorded as **inconclusive**, separate from successful runs.

### 3.3 Rawaa (Items 1 & 2)
- **AI Tool & Model:** ChatGPT (OpenAI) — `GPT-6.2` in the active session (earlier session versions: **Unverified / غير موثّقة**).
- **Input Classification:** **Unverified / غير موثّقة** (not explicitly classified in disclosure; no private chats or sensitive data attached).
- **Outputs & Linked Artifacts:** Assisted with main-screen UI sketch preparation, documentation comparison against P3-R2, report structure preparation, and Trello progress documentation (linked repository commit/PR artifact: **Unverified / غير موثّقة**).
- **Human Review & Verification Evidence:** Manually reviewed documents and diagrams, and locally verified Proposal and P3 Design Status links using Visual Studio Code Markdown Preview. Final team review and approval remain pending; no new runtime tests were performed, and no unexecuted test results were claimed.

### 3.4 Yazan (Review Items `6.1–6.3`)
- **AI Tool & Model:** AI assistant — Specific tool name and model version: **Unverified / غير موثّقة**.
- **Input Classification:** Internal team project artifacts (Samy's requirements and `UC-01` specifications) with zero personal or university-sensitive data entered.
- **Outputs & Linked Artifacts:** Assisted in drafting and formatting the `Acceptance Matrix` and the `UC-01` Sequence Diagram for review items `6.1–6.3`, committed at `933089073ebb325facc2f179d7f9287240d08655`.
- **Human Review & Verification Evidence:** Fully reviewed, edited, and verified against Samy's requirements (`f5b52e3`) and `UC-01` prior to approval and commit (`933089073ebb325facc2f179d7f9287240d08655`).

### 3.5 Shehab Shehab (`RS-25` Rule Catalogue, `RS-24` Pre-Coding Review & Midterm Design Decisions)
- **AI Tool & Model:** Google Gemini (web chat assistant) — Model version: **Unverified / غير موثّقة**.
- **Input Classification:** Internal team project specifications, approved P3-R2 contract files (`p3_draft.hpp`, `BEHAVIOR_AND_GATES.md`), `RS-24` pre-coding review proposal (`RS24_PRECODING_REVIEW_EN.md`, test matrix `W01–W26`), and team AI-use disclosures (zero personal, university-sensitive, or secret data entered).
- **Outputs & Linked Artifacts:**
  - Assisted in structuring and aligning `RS-25_Rule_Catalogue.md` and `RS-25_Rule_Tests_Spec.md` (`PR #6`, branch `rs-25-rule-catalogue`).
  - Assisted in cross-checking Ameen's `RS-24` pre-coding proposal (`feature/rs24-sqlite-stores`, commit `3766519`) against P3-R2 rules and drafting the `RS-24` Trello pre-coding review comments.
  - Assisted in structuring the Midterm Design Decisions & Alternative Comparison and consolidating the team AI-use log in `docs/midterm/shehab/DESIGN_DECISIONS_AND_AI_LOG.md` (**PR #9**, branch `docs/midterm-shehab-design-decisions-ai-log`).
- **Human Review & Verification Evidence:** Manually reviewed and verified all generated text, comparison criteria, rule definitions, `RS-24` pre-coding decisions, and member disclosures line-by-line against `p3_draft.hpp`, `BEHAVIOR_AND_GATES.md`, and team statements before posting on Trello or committing to GitHub. No runtime code or test execution was performed, and all `RS-25` and `RS-24` tests remain explicitly marked as **Planned / Not Run**.

### 3.6 Ameen Abd Alkader (Architecture, Class Diagrams, Feasibility Evidence — `PR #8` & `RS-24` Proposal)
- **AI Tool & Model:** ChatGPT (OpenAI) — `GPT-6` (model versions across all prior sessions: **Unverified / غير موثّقة**).
- **Input Classification:** Internal Rivive Shield project materials (P3-R2 contracts, design files, task instructions) along with general technical references and fictitious examples (no private chats or sensitive files attached).
- **Outputs & Linked Artifacts:**
  - Assisted in drafting and organizing the Architecture section, preparing PlantUML class diagram sources/renderings, summarizing Feasibility Evidence and test boundaries, documenting Technical Risks and dependencies, and assembling Midterm documentation under **PR #8** (revision `5cfc96c`).
  - Assisted in drafting the `RS-24` SQLite pre-coding design proposal and Windows x64 test matrix on branch `feature/rs24-sqlite-stores` (commit `3766519`).
- **Human Review & Verification Evidence:**
  - Corrected the containment relationship between `IncidentRecord` and `PreparedAttemptTermination` to `1 → 0..*`; Usama verified the fix and confirmed the approved PlantUML source remained intact at commit `5cfc96c`.
  - Rawaa confirmed receipt of materials, reviewed the Architecture section, and verified diagram links.
  - Comprehensive human verification by Ameen of all attributes, methods, and relationships is still incomplete, and independent review by Shehab remains required.
  - For `RS-24`, the proposal passed Shehab's Pre-Coding Review with clarifications on Trello, with no implementation or runtime test completion claimed.

---

## 4. Privacy Boundary, Tool Accessibility & Product Architecture Compliance

- **Strict Privacy & Data Boundary:** Only fictitious test scenarios, public documentation, and approved project specification artifacts were shared with AI assistants. Zero personal data, university/college credentials, private student records, or repository secrets were entered into any AI tool.
- **Free / Equivalent Tool Path Confirmation:** No paid AI subscriptions or proprietary paid tools are required to reproduce, review, or verify any deliverable in this submission. All documentation drafting, Markdown verification, and diagram checks can be performed using free web tiers or standard open-source/local tools (e.g., Visual Studio Code, PlantUML, and Git).
- **Development Assistance vs. Rule-Based Product:** All AI tools documented in Section 3 were used strictly as **offline, design-time drafting and verification aids**. Per the approved P3-R2 architecture (`p3_draft.hpp`), the Rivive Shield software product itself contains **zero runtime AI or LLM components** and relies exclusively on deterministic, compiled C++ rules and explicit operator approvals.
