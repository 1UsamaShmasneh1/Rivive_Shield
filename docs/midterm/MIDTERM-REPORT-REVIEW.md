# Rivive Shield — Midterm submission review draft

**Status:** Review candidate only; not an approved submission or evidence of runtime acceptance.  
**Course rubric:** Proposal and scope 20, requirements 40, system design 40.  
**Baseline:** [P3-R2 working design](../design-proposals/P3_STATUS.md). [Repository README](../../README.md) · [Live backlog](https://trello.com/b/GeLevegk/riviveshield) · [Master submission card](https://trello.com/c/89GvPD42).

## 1. Proposal and scope

The operator of a classroom booking service needs more than a failure label: they need evidence of what failed, a bounded action they can approve, and a way to verify the result. Rivive Shield separates an educational booking target from a C++/wxWidgets desktop monitor and recovery controller. Booking users create or inspect study-room reservations; an operator reviews incidents, decisions and their outcomes. The team and lecturer review the resulting design and evidence.

The first version is a Windows x64 lab demonstration using fictitious data. It uses predefined diagnosis and recovery rules, an explicitly owned target, a separately approved plan and verification before recording recovery. No external/local AI model runs inside the product. AI used in preparation must be documented and human-reviewed; course policy permits fictitious or public AI inputs only; contributor-level verification is still open. Broader hosting, additional recovery actions and unsupported targets are outside this scope.

Manual diagnosis is simpler but harder to audit consistently. General monitoring can flag symptoms, but does not by itself enforce an exact reviewed recovery plan. The chosen design makes boundaries and outcomes visible. Planned evaluation: at least ten lab runs as a target, with no unauthorized or duplicate action and no loss of valid fixture data. These are goals, not observed results. Open questions: who runs each case, the actual evaluation date, usability of the operator screen, and future hosting/measurement safeguards.

- **Proposal:** [7 December final-review candidate](PROPOSAL-REVIEW.md) (nine criteria; exported and visually checked A4 PDF: 2 pages). Usama approved the exact two-page proposal on 7 December; [approval record](https://trello.com/c/bqeA0FRK). The [17 November baseline](../01-proposal-updated-2026-11-17.md) remains available for provenance.
- **Feasibility:** [Ameen's pinned evidence and limits](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/FEASIBILITY_EVIDENCE_AND_LIMITS.md). Historical syntax/tooling checks do not establish integrated acceptance.
- **Proposal ownership:** [Usama's checklist](https://trello.com/c/bqeA0FRK). Use the recorded forum/lecturer evidence rather than inferring approval of this new draft.

## 2. Requirements

| Story | Actor and goal | Planned acceptance coverage |
| --- | --- | --- |
| US-01 | Booking user creates a valid reservation and receives an observable response. | AT-01 to AT-04 |
| US-02 (central) | Operator investigates and recovers a supported incident using explicit evidence and approval. | AT-05 to AT-11 |
| US-03 | Operator inspects application status and incident history without changing either. | AT-12 |

**UC-01:** Diagnose a supported incident on an owned booking service. If writers are already stopped, verify SQLite read-only for that process generation, prepare a fresh Start plan, obtain explicit approval, validate and claim the exact plan once, then start and verify independently. Mark Recovered only after confirmed persistence. Decline closes only after the closure guards and durable write. Failure or insufficient evidence leads to NeedsReview without an automatic retry; failed persistence leaves the last confirmed durable state and uncertainty. Force-stop, if explicitly needed, requires its own new plan and approval; after stop is confirmed, read-only SQLite verification and a fresh Start plan are still required.

- [Samy's requirements and worked use case](samy/Samy_Midterm_Requirements_UseCase_Review_v2.md) · [Use Case SVG](samy/Samy_Midterm_UseCase_P3R2.svg) · [editable DOT](samy/Samy_Midterm_UseCase_P3R2.dot)
- [Sequence and planned acceptance procedures](../../RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md) · [Trello requirements](https://trello.com/c/pqlTYhDP)
- **Planned-task backlog:** [Trello — Rivive Shield](https://trello.com/b/GeLevegk/riviveshield). Confirm priorities during final review.
- Every case is **Planned / Not Run**. This packet does not claim an executed end-to-end test or RS-15 delivery.

## 3. System design

**Boundaries:** The browser booking UI calls a separate booking backend with its own SQLite store. The desktop incident controller coordinates monitoring, deterministic diagnosis, exact operator approvals, bounded process control and independent verification. Booking persistence and the incident log stay distinct. The runtime must not equate an HTTP response, unverified process state or an uncommitted write with successful recovery.

**Patterns and trade-offs:** The Repository Pattern separates booking logic from SQLite persistence. An explicit finite state machine makes permitted transitions and uncertain outcomes reviewable; compiled deterministic rules narrow diagnostic behavior at the cost of fewer supported incidents. Unrestricted recovery commands and runtime AI are not selected for the first version.

- [Architecture subsection (PR #8, merged)](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/e5002079689f1c68af8a612666fde0b2eed92e84/ARCHITECTURE_SECTION_EN.md) · [Class diagram source audit](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/CLASS_SOURCE_AUDIT.md)
- Other design diagrams: [Use Case SVG](samy/Samy_Midterm_UseCase_P3R2.svg) · [UC‑01 Sequence source](../../RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md).
- Class views (pinned review sources): [Booking](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/booking_exact.svg), [Incident](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/incident_exact.svg), [Monitor](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/monitor_exact.svg), [Process](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/process_exact.svg), [Recovery](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/recovery_exact.svg), [UI](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/ui_exact.svg), [Value types](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/values_exact.svg).
- [Integration revision of design alternatives and AI-use log](shehab/DESIGN-REVIEW-INTEGRATION.md) · [Shehab's merged PR #9 source](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d54343bbad2b8f3ce2380bcbb3251e2bf40177ed/docs/midterm/shehab/DESIGN_DECISIONS_AND_AI_LOG.md). The owner approved exact head `091a307`; see [merge `d54343b`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/d54343bbad2b8f3ce2380bcbb3251e2bf40177ed).
- **Main-screen sketch approved by Usama (7 December 2026).** [Approved editable SVG and preview](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/425d8540d05acf31c89a19b702fac17d94ddee78/docs/midterm/diagrams/rawaa-main-screen-uc01-review.svg) · [Approval record on Rawaa's Trello card](https://trello.com/c/BVUaBM6f). This exact revision preserves Rawaa’s main-screen layout and concept and uses the official logo with a transparent background. The fictional incident is awaiting approval of an exact Start plan for one owned target after stopped writers and the read-only SQLite check. Activity and target health reflect the same pre-approval state; independent verification has not started, and Force-stop requires its own plan and approval. The SVG is an editable recreation, not Rawaa’s original source or proof of implementation. The [older independent wireframe](diagrams/main-screen-review-wireframe.svg) is historical and not the approved sketch.

### Technical review evidence

- **PR #8 (Ameen):** At `5cfc96c`, all seven PlantUML sources and three contract references match adopted P3-R2 `2f9267f` (10/10). The [source-to-render review](PR-8-AND-9-TECHNICAL-REVIEW.md#pr-8--architecture-and-class-diagrams) also matched 68 diagram nodes, 489 member lines and 10 explicit relationships, including the corrected `1 → 0..*` incident composition. Any macOS or “DRAFT / Mac pending” label in archived figures is historical; the active scope is Windows x64. Usama accepted this team review in place of a separate Shehab review for PR #8 only; see [merge `e500207`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/e5002079689f1c68af8a612666fde0b2eed92e84). It is not a runtime test.
- **PR #9:** Preserve the Repository Pattern and explicit state machine. In the final design record, qualify deterministic outputs by identical evidence, rule version, plan inputs and evaluation context; retain Shehab’s original speed and cost wording as design rationale, not as measured evidence; say *development-time AI assistance outside the running product*, not *offline AI assistance*, because the log includes web tools. The owner subsequently approved exact head `091a307`; see [merge `d54343b`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/d54343bbad2b8f3ce2380bcbb3251e2bf40177ed).

### Contribution evidence (verify before release)

| Contributor | Work reflected in this candidate | Evidence or status |
| --- | --- | --- |
| Usama | Proposal/scope audit and package coordination | [Proposal card and review record](https://trello.com/c/bqeA0FRK); approved [two-page proposal source](PROPOSAL-REVIEW.md). |
| Samy | Requirements, UC-01 and Use Case diagram | [Merged PR #10](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/10). |
| Ameen | Architecture, class sources and feasibility | [PR #8](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/8), [merge `e500207`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/e5002079689f1c68af8a612666fde0b2eed92e84); team review accepted for PR #8 only. |
| Shehab | Design decisions, alternatives and AI-use log | [PR #9](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/9), [merge `d54343b`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/d54343bbad2b8f3ce2380bcbb3251e2bf40177ed); exact head approved. |
| Yazan | UC-01 sequence and acceptance traceability baseline | [49cef2c](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/49cef2cde117065e7eddc75800571eda22ed36cf); repaired source and procedures in this branch are separate review edits. |
| Rawaa | ChatGPT-assisted main-screen redesign from a reference supplied by Usama; local report integration and documentation review reported separately | [Rawaa’s redesign](diagrams/rawaa-main-screen-redesign-original.png) · [Trello evidence](https://trello.com/c/BVUaBM6f#action-6b171545a879e1a4a0a73ec5). Usama integrated and approved the separate [editable SVG](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/425d8540d05acf31c89a19b702fac17d94ddee78/docs/midterm/diagrams/rawaa-main-screen-uc01-review.svg). The PNG is historical design evidence; the approved SVG remains the submission sketch. |

### Release checklist

See the [rubric-to-evidence map and individual handoff template](RUBRIC-EVIDENCE-REVIEW.md) for exact review and submission gaps.

- [x] Usama approved the exact proposal; the rendered PDF was visually verified at two pages.
- [x] Usama approved the exact transparent-logo sketch revision after its SVG source and rendered preview were checked.
- [x] Record both documentation merges: PR #8 at `5cfc96c` ([merge `e500207`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/e5002079689f1c68af8a612666fde0b2eed92e84), owner accepted the team review for this PR only) and PR #9 at `091a307` ([merge `d54343b`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/d54343bbad2b8f3ce2380bcbb3251e2bf40177ed), owner approved the exact head).
- [x] Verify the UC-01 Sequence render and report/README evidence navigation at a pinned review candidate. At [`6af0266`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/6af0266451d535da285c67248c45b821dc793a08), 45 unique link destinations resolved and the Mermaid source matched the visually checked GitHub Preview. Repeat the scoped evidence check if a later revision changes the source or target files.
- [ ] Close the outstanding human-review and permitted-input evidence gates. The [six-member AI log](shehab/DESIGN-REVIEW-INTEGRATION.md#3-team-ai-use-record-consolidated-log--all-6-members) records actual use; it does not establish team-wide privacy compliance. Ameen’s full human review of AI-assisted content remains incomplete, and team-wide evidence for permitted inputs has not been established. The PR #8 and #9 merge approvals do not close those gates.
- [ ] Record one owner-approved immutable commit URL for the team’s individual upload files. The full SHA of a review candidate is not a submission approval.
- [ ] Each student uploads their own short file containing that commit URL and the actual contributors. A forum link, branch, tag or another person's upload does not count.
