# Midterm rubric and evidence map

**Status:** Team review candidate, not a final SHA, a grade, or evidence of tested runtime acceptance. This map follows the [master submission checklist](https://trello.com/c/89GvPD42), which transcribes the lecturer’s midterm announcement. The assessed areas are proposal and scope (20), requirements (40) and design (40), totaling 100 points and 30% of the course. The README is mandatory but not separately scored.

The proposal is the owner-approved two-page PDF backed by the [pinned source](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/12c6eaf60cd6426151c2f0f972551415d85678bb/docs/midterm/PROPOSAL-REVIEW.md) and [proposal card](https://trello.com/c/bqeA0FRK). Its date and open-review wording describe the drafting point; the separate approval record supersedes that wording. Do not change the approved artifact just to update its status.

## Proposal and scope · nine topics

| Rubric topic | Evidence in the proposal | What the evidence does and does not establish |
| --- | --- | --- |
| 1. Problem and need | [§1](PROPOSAL-REVIEW.md#1-problem-and-need) | Operator lacks enough evidence to safely diagnose and verify recovery; need is distinct from the proposed controller. |
| 2. Proposed solution | [§2](PROPOSAL-REVIEW.md#2-proposed-solution) | Controlled lab controller, bounded diagnosis, explicit action approval and independent verification; the proposal can evolve. |
| 3. Users and stakeholders | [§3](PROPOSAL-REVIEW.md#3-users-and-stakeholders) | Identifies the operator, booking user, team and lecturer and what each needs. |
| 4. Current approach and alternatives | [§4](PROPOSAL-REVIEW.md#4-current-approach-and-alternatives) | Compares manual handling and monitoring/alerting; articulates a reason to switch in a small lab without claiming usability has been proven. |
| 5. Goal, objectives and measures | [§5](PROPOSAL-REVIEW.md#5-goal-objectives-and-measures) | Specifies at least 10 planned runs and three zero-event targets. See the [adopted internal evaluation checkpoint](#adopted-internal-evaluation-checkpoint) below; operators and run availability are not confirmed. |
| 6. First version and boundaries | [§6](PROPOSAL-REVIEW.md#6-first-version-and-boundaries) | Identifies MVP hypothesis, Windows x64 local scope, operator walkthrough, and separate deferred/excluded features. |
| 7. Feasibility, constraints and risks | [§7](PROPOSAL-REVIEW.md#7-feasibility-constraints-and-risks) | Historical tooling and isolated checks, constraints and mitigations; integrated results and a new effort/budget estimate are not asserted. |
| 8. Value and AI | [§8](PROPOSAL-REVIEW.md#8-value-and-ai) | Educational noncommercial value; distinguishes development-time tools from the no-runtime-AI MVP and reserves evaluation of future AI. |
| 9. Open questions | [§9](PROPOSAL-REVIEW.md#9-open-questions) | Identifies unconfirmed test allocation, operator understanding, future performance measures and hosting safeguards. |

## Evidence across the report

| Rubric area | Links to evidence | Before freezing the submission |
| --- | --- | --- |
| Report and README | [Unified three-part report](MIDTERM-REPORT-REVIEW.md); [README](../../README.md); [master checklist](https://trello.com/c/89GvPD42) | Review at a single immutable candidate, including rendered navigation and original vs. current documents. |
| Forum and lecturer decision | [Proposal owner card](https://trello.com/c/bqeA0FRK); [README attribution](../../README.md) | Verify the one team thread, names, proposal link and exact approval/reply in the course forum; team approval of the proposal here is not lecturer evidence or individual submission. |
| Requirements | [US‑01–US‑03 and UC‑01](samy/Samy_Midterm_Requirements_UseCase_Review_v2.md); [Yazan’s acceptance matrix](../../RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md); [Trello backlog](https://trello.com/b/GeLevegk/riviveshield) | Verify titles/priorities across the planned-task backlog. The central story is US‑02; AT‑01–AT‑12 are documented and were not run; AT‑05 covers the reverted-feature boundary. |
| Architecture and UML | [System design](MIDTERM-REPORT-REVIEW.md#3-system-design); [Use Case SVG](samy/Samy_Midterm_UseCase_P3R2.svg); [Sequence source and procedures](../../RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md); [Ameen’s pinned class-diagram audit](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c06ffb3955caaa98698ab87c94efc9b280/CLASS_SOURCE_AUDIT.md) | PR #8 at `5cfc96c` passed the scoped team review against P3-R2; Usama accepted that review for this PR only ([merge `e500207`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/e5002079689f1c68af8a612666fde0b2eed92e84)). the [UC-01 Mermaid diagram at a331f7a](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/a331f7ac63c540c987e19f377fdd83a54ed6cc32/RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md#2-sequence-diagram--uc-01-aligned-with-samy-7f4ef96--p3-r2-state-policy) displayed visually in GitHub Preview on 8 December; this verifies presentation, not acceptance execution. |
| Design rationale and AI-use evidence | [Integrated decisions, patterns and AI-use log](shehab/DESIGN-REVIEW-INTEGRATION.md); [Shehab’s PR #9](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/9) | Usama approved exact head `091a307` ([merge `d54343b`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/d54343bbad2b8f3ce2380bcbb3251e2bf40177ed)); `7412e13` is the historical design-review baseline. Keep the integrated six-member log, and distinguish actual-use documentation from outstanding human-review and permitted-input evidence. Do not add guessed versions or unsupported claims of performance, privacy or cost. |
| Sketch and contribution attribution | [Approved exact sketch](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/425d8540d05acf31c89a19b702fac17d94ddee78/docs/midterm/diagrams/rawaa-main-screen-uc01-review.svg); [approval and current cover on Rawaa’s card](https://trello.com/c/BVUaBM6f); [six-person evidence table](MIDTERM-REPORT-REVIEW.md#contribution-evidence-verify-before-release); [current allocation](../../README.md#approved-team-responsibilities) | The owner approved the specific sketch, not the entire report. Validate each actual contributor against their evidence; attribution does not reassign tasks. |
| Individual submission | [Master workflow and announced deadline](https://trello.com/c/89GvPD42) | Freeze one full 40-character SHA after review. Every contributing student uploads their own short file and retains their receipt. No final SHA or receipts have been verified here. |

## Adopted internal evaluation checkpoint

**Target: 15 January 2027, before the reported final deadline of 18 January.** The three-day buffer is for fixing and documenting results if the integrated Windows build is ready. Usama adopted this internal target on 8 December 2026. It is not a lecturer-set practical assessment, a record that any run occurred, or a change to the approved two-page proposal or the 21 December midterm submission date. Execution remains subject to readiness.

- **Outcome:** Show that the Windows x64 booking target and recovery controller preserve safe operator-approved operation across at least 10 integrated runs with fictitious fixtures.
- **Coverage:** 2 normal/no-action, 3 owned-target allowed-recovery, 3 ambiguous or failed verification, and 2 duplicate-request or uncertain-persistence cases. Map each run to a specific [planned acceptance procedure](../../RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md).
- **Measures fixed before testing:** 0 unauthorized state changes, 0 duplicated recovery actions, and 0 valid fixture records lost. Do not count an inconclusive outcome as a pass. Record Windows build, exact Git SHA, case ID, operator/reviewer, expected/actual results and evidence links.
- **Readiness:** An integrated testable build and agreed operators are prerequisites. If they are missing, report the evaluation as not run and revise the internal target before presenting results.

**Status:** Planned / Not Run. This does not require any coding or runtime evidence to be claimed in the midterm.

## Individual handoff · fill only after the candidate is frozen

```text
Rivive Shield — Midterm
Repository commit: https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/<approved-full-commit-sha>
Actual contributors: <names verified by the team against the evidence>
```

Send the confirmed full commit link and evidence-backed contributor list to the team before anyone uses this template. **Midterm submission date: Monday, 21 December 2026**, adopted by the team lead on 8 December based on the lecturer’s verbal announcement. No cutoff time has been confirmed. A Trello move, forum post or tag cannot substitute for each student’s submission.
