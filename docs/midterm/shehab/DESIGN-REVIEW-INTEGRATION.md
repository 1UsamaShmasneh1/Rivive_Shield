# Midterm Deliverable: Design Decisions, Alternatives & AI-Use Record

> Integration review copy of [Shehab’s merged PR #9 source](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d54343bbad2b8f3ce2380bcbb3251e2bf40177ed/docs/midterm/shehab/DESIGN_DECISIONS_AND_AI_LOG.md), based on owner-approved head `091a307`. This integrated copy retains the full disclosure log; it does not establish runtime or performance evidence.

- **Owner:** Shehab Shehab
- **Reviewer:** Usama Shmasneh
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
| **Determinism & Auditability** | **Auditable by design.** Given identical typed evidence, rule version, plan inputs and evaluation context (including time when relevant), the same evaluation is expected to produce the same diagnosis and rule audit. Record those inputs when comparing results. | **Low.** Probabilistic token generation can yield inconsistent plans across identical inputs and complicates strict audit trails. |
| **Safety & Boundary Enforcement** | **Strict.** Enforces compile-time `ActionId` bounds, strict target ownership (`ProcessIdentity`), and mandatory operator `Approval::matches` gates; escalates inconclusive inputs to `NeedsReview`. | **Risk-Prone.** Susceptible to hallucinated commands, unowned PID targeting, or bypassing multi-step verification gates (`DatabaseCheck` before restart). |
| **Offline & Zero-Cost Operation** | **Guaranteed.** Runs 100% locally in native C++ with zero network dependencies, API keys, or paid subscriptions. | **Degraded / Costly.** Requires external API connectivity (violating offline resilience) or heavy local GPU/RAM overhead and recurring token costs. |
| **Latency & Failure Recovery Speed** | **Sub-millisecond.** Immediate rule evaluation during active service outages without network timeouts. | **High Latency (seconds).** Inference delays and network timeouts risk compounding downtime during critical loopback failures. |
| **Extensibility & Rule Updates** | **Controlled (Trade-off).** Adding new fault patterns requires C++ code changes, peer review, and recompilation. | **Flexible.** Can adapt to novel or unstructured log descriptions via prompt updates without recompilation. |

> The original speed and cost wording is retained as design rationale, not as evidence of measured performance or cost.

### Selection Justification
**Option A** was selected because Rivive Shield is a safety-critical local supervision and recovery supervisor where false-positive process termination or unverified SQLite writes can corrupt active booking state. Option A uses deterministic local decision rules under fixed inputs, retains the original zero-cost/offline design rationale, and follows the P3-R2 operator-approval design, accepting the trade-off that novel/ambiguous faults are safely escalated to `IncidentStatus::NeedsReview` rather than handled autonomously.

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
  - *Benefits:* Makes transitions auditable (`RuleAudit`) and repeatable for equivalent inputs without runtime AI dependencies, strict operator approval gates (`Approval::matches`), and safe escalation to `NeedsReview` whenever evidence is incomplete, contradictory, or HTTP-only.
  - *Costs / Trade-Offs:* Novel or ambiguous faults cannot be resolved automatically, and adding or updating diagnostic rules requires code review and recompilation rather than dynamic runtime rule loading.

---

## 3. Team AI-Use Record (Consolidated Log — All 6 Members)

### 3.1 Samy (Requirements, User Stories & `UC-01`)
- **AI Tool:** ChatGPT (OpenAI), GPT-6 and GPT-6.2 as reported; other versions, if any, are unrecorded.
- **Input Data Note:** Team-internal project documentation, design contracts and task-board content, plus fictitious scenarios and test examples (self-report). This is not an exclusively public/fictitious-input attestation.
- **Task & Outputs:** Assisted with requirements, user stories, acceptance criteria, UC-01, Use Case diagram and contribution-alignment reviews. Reviewed and edited outputs entered the midterm at [`7f4ef96`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/7f4ef9686478014bd23a65a7564ce7b0229b5c1f), merged through [PR #10](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/10).
- **Human Verification & Scope Status:** Samy personally reviewed the stories, criteria, and main and alternative flows, and corrected the Trello link and diagram layout. Final diagrams are SVG and DOT. No new runtime tests were run.

### 3.2 Usama Shmasneh (`RS-07` Item 5)
- **AI Tool:** ChatGPT by OpenAI (specific model version: **Unknown / Unrecorded**).
- **Task & Outputs:** Usama reports that he used ChatGPT to complete project tasks and prepare documentation faster. A documented example is preparing Windows test commands and interpreting outputs for `RS-07` Item 5.
- **Human Verification & Scope Status:** Usama manually checked the [Windows x64 test results](https://trello.com/c/4xui3soD#action-6b04a643d93cd5b31953598a). `Complete` and `DelayedSplit` each captured the expected complete response in `10/10` runs. `Incomplete` passed `10/10` negative checks, with no complete response recorded. One `32 KiB` attempt remained inconclusive at `WAIT_READY` before any request was sent; a separate repeat passed `3/3`. These are scoped local results, not integrated acceptance. Usama reports personally reviewing the project work to date; this is not final approval of an exact submission commit.
- **Input and submission scope (contributor self-report):** Usama confirmed that the AI use addressed by this input review was for internal assistance only and that its outputs were not incorporated into the midterm report or diagrams. This does not certify that all inputs were public or fictitious and does not establish team-wide compliance. No underlying material or private disclosure details are reproduced here.

### 3.3 Rawaa (Items 1 & 2)
- **AI Tool:** ChatGPT. Rawaa reported `GPT-6.2` for her active disclosure session; the exact model used to redesign this image is **Unknown / Unconfirmed**.
- **Task & Outputs:** Rawaa used ChatGPT to redesign the main screen from an initial image supplied by Usama. [Rawaa’s original PNG](../diagrams/rawaa-main-screen-redesign-original.png) is retained as contribution evidence. She also reported P3-R2 documentation alignment, report-structure drafting, and Trello progress tracking.
- **Human Verification & Scope Status:** Rawaa reported manually checking documents and diagrams and locally checking the Proposal and P3 Design Status links. Usama approved the [separate integrated SVG](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/425d8540d05acf31c89a19b702fac17d94ddee78/docs/midterm/diagrams/rawaa-main-screen-uc01-review.svg); the PNG is not the approved sketch or a runtime screenshot. See [Rawaa’s own disclosure](https://trello.com/c/cJG1z0aR#action-6b09ef68bead7260a64e27ea) and [artifact provenance](https://trello.com/c/BVUaBM6f#action-6b171c5424df11c9534af4ee).
- **Input Data Note:** The reference was project artwork supplied by Usama. Whether that source and the other materials used were public or fictitious is not independently confirmed.

### 3.4 Yazan Ganem — acceptance documentation and review (Items `6.1–6.3`)
- **AI tool:** Google Gemini. The exact model version used in the prior sessions was not verified.
- **Inputs (contributor disclosure):** Team-internal project material (P3-R2, UC-01 requirements, review files and task instructions), plus general technical material and fictitious examples. Yazan reports that he did not enter personal data. No source materials or private chats are reproduced here. This is not confirmation that the project inputs were exclusively public or fictitious.
- **Outputs and human review (contributor disclosure):** Gemini assisted with the acceptance and traceability matrices (`AT-01`–`AT-12`), UC-01 Sequence Diagram, six-member contribution index, wording of [PR #6](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/6) peer-review notes, and local Windows build/run steps. Yazan reports manually reviewing and editing the design artifacts against UC-01, P3-R2 and team feedback, and manually checking his RS-25 notes before sending them. He reported a local Windows build and launch of `RiviveShield.exe`; that is separate from acceptance execution. All 12 cases remain **Planned / Not Run**.
- **Contribution evidence pinned by the team:** [`9330890`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/933089073ebb325facc2f179d7f9287240d08655) shows the matrix and sequence alignment; [`49cef2c`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/49cef2cde117065e7eddc75800571eda22ed36cf) shows the later force-stop flow documentation correction. Both modify the Yazan deliverable cited in his submission card. Attribution here follows the named deliverable and documented team review, not the GitHub author account alone. Neither diff proves an AI session or final approval. [Samy’s review of `49cef2c`](https://trello.com/c/9kKLVHAa#action-6b14965953e256df5533d39e) covers documentation and design, not runtime.
- **Package navigation check (team verification, 8 December 2026):** At [`57f3220`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/57f3220b2540f1ea909ea39d1a5ae490099412b6), the README and report resolve in both directions, both evidence tables name all six contributors, and the linked Yazan source contains the 12 case IDs and the UC-01 Mermaid block. `57f3220` itself changes README navigation only; it is not Yazan’s authored revision. This check does not certify Mermaid rendering, each individual evidence link, or final package acceptance.

### 3.5 Shehab Shehab (`RS-25` Rule Catalogue, Verification Matrix & Midterm Design Decisions)
- **AI Tool:** Google Gemini (web chat assistant; exact model build: **Unknown / Unrecorded**).
- **Task & Outputs:** Assisted in structuring and aligning `RS-25_Rule_Catalogue.md` and `RS-25_Rule_Tests_Spec.md` (`PR #6`, branch `rs-25-rule-catalogue`) with the P3-R2 contract baseline (`p3_draft.hpp`, `BEHAVIOR_AND_GATES.md`), structuring the Midterm Design Decisions & Alternative Comparison, and consolidating the team AI-use log.
- **Input Data Note:** Only approved project specification/contract files and team AI-use summaries were provided; no personal, university-sensitive, or secret data was entered.
- **Human Verification & Scope Status:** Manually reviewed all generated text, comparison criteria, and rules line-by-line against `p3_draft.hpp` and `BEHAVIOR_AND_GATES.md`, verified diffs on GitHub, and pushed updates for team review. No runtime code or test execution was performed, and all RS-25 tests remain explicitly marked as **Planned / Not Run**.
- **Separate RS-24 pre-coding disclosure:** [Shehab’s Trello log](https://trello.com/c/cJG1z0aR#action-6b1724e2334564c761effbad) reports AI assistance in comparing the proposal and W01–W26 with P3-R2 and the checklist. For that review he reports public/technical inputs, no personal/student/college-sensitive information, and manual verification of notes, schema, PRAGMA requirements and the test matrix. This scope does not cover all midterm uses or constitute the independent PR #8 review.

### 3.6 Ameen (Architecture, Class Diagrams & Feasibility Evidence — `PR #8`)
- **AI Tool:** ChatGPT (OpenAI). Ameen reports GPT-6 for the current session; earlier model versions were not independently recorded.
- **Input Data Note:** Team-internal design, contract and task materials, public technical materials, and fictitious examples (self-report).
- **Task & Outputs:** Architecture, Class Diagrams, feasibility and test limitations, dependencies and technical risks entered midterm materials at [PR #8](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/8), revision `5cfc96c`. Separate AI-assisted RS-24 SQLite proposal and Windows x64 test planning received pre-coding review with clarifications, not implementation or test acceptance.
- **Human Verification & Scope Status:** The `IncidentRecord`–`PreparedAttemptTermination` relation was corrected to `1 → 0..*`; Usama verified that correction and preservation of approved PlantUML, and Rawaa acknowledged the architecture and diagram links. Ameen reports that his full review of attributes, methods and relationships is incomplete. Usama accepted the team review in place of a separate Shehab review for PR #8 only ([merge `e500207`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/e5002079689f1c68af8a612666fde0b2eed92e84)). That decision does not complete Ameen’s remaining human review of AI-assisted content.

---

## 4. Privacy Boundary, Tool Accessibility & Product Architecture Compliance

**Documentation baseline:** The team lead accepts recording the disclosures available at this checkpoint. This is not a blanket privacy attestation or approval of an incomplete human review. No additional contributor statements or private source materials are required to record this baseline.

- **Strict Privacy & Data Boundary:** For the submission, use only fictitious scenarios and public information as AI inputs. Never share personal or college information, credentials, private student records, or repository secrets. Individual statements above are contributor reports; the team-wide input audit remains incomplete.
- **Free / Equivalent Tool Path Confirmation:** No paid AI subscriptions or proprietary paid tools are required to reproduce, review, or verify any deliverable in this submission. All documentation drafting, Markdown verification, and diagram checks can be performed using free web tiers or standard open-source/local tools (e.g., Visual Studio Code, PlantUML, and Git).
- **Development Assistance vs. Rule-Based Product:** All AI tools documented in Section 3 were used strictly as **development-time drafting and verification aids outside the running product**. Per the approved P3-R2 architecture (`p3_draft.hpp`), the Rivive Shield software product itself contains **zero runtime AI or LLM components** and relies exclusively on deterministic, compiled C++ rules and explicit operator approvals.
