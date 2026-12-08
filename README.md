<div align="center">

# Rivive Shield

**Evidence-first recovery for a study-room booking service**

Software Development Methods · Midterm · Windows x64

[Proposal](#proposal-and-scope) · [Requirements](#requirements-and-use-case) · [System design](#system-design) · [Acceptance](#acceptance-and-evidence) · [Team](#team-and-contributions)

<a href="https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/diagrams/rawaa-main-screen-uc01-review.svg"><img src="https://raw.githubusercontent.com/1UsamaShmasneh1/Rivive_Shield/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/ui-sketch.png" alt="Approved Rivive Shield operator-screen mockup, showing a proposed Start action awaiting operator approval" width="860"></a>

<sub>Approved operator-screen mockup · Original design concept by Rawaa Hagrs · Not a runtime screenshot</sub>

</div>

> [!NOTE]
> **Delivery status: proposal, requirements and design.** The P3-R2 working baseline and documented technical reviews are in place. Integrated acceptance cases **AT-01–AT-12 are Planned / Not Run**. Tooling and isolated feasibility checks are not evidence of a complete recovery run.

## Proposal and scope

A booking service can stop responding without telling its operator what failed or whether a restart is safe. Rivive Shield is designed to show the operator the evidence, request approval for a specific recovery action, and distinguish verified recovery from an uncertain outcome.

The first milestone is a Windows x64 lab demonstration with fictitious booking data and one owned target. The booking application operates independently. The controller uses predefined rules, not a model running inside the product. Arbitrary commands, HTTPS decryption, unauthorized targets and modifying booking records as a recovery shortcut are outside this scope.

| Start here | What it covers |
| --- | --- |
| [Approved two-page proposal](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/PROPOSAL-REVIEW.md) | Problem, stakeholders, alternatives, success criteria, constraints and risks |
| [Integrated midterm report](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/MIDTERM-REPORT-REVIEW.md) | Proposal, requirements and system-design evidence in one document |
| [P3-R2 working baseline](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/design-proposals/P3_STATUS.md) | Adopted design contracts and their scope |

The linked evidence is pinned to reviewed GitHub revisions. Some source documents retain their original review headings and historical checklist instructions. This README is the landing page for the current handoff; Trello tracks delivery progress.

## Requirements and use case

| User story | Observable goal | Planned acceptance |
| --- | --- | --- |
| **US-01 · Book a room** | The booking user can receive a clear result for a valid booking, a conflict, invalid input or a storage error. | [AT-01–AT-04](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md#at-01--us-01) |
| **US-02 · Diagnose and recover** | The operator can review evidence and approve one exact action for a supported incident. | [AT-05–AT-11](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md#at-05--us-02--uc-01) |
| **US-03 · Inspect status and history** | The operator can review application and incident history without changing state. | [AT-12](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md#at-12--us-03) |

**UC-01 · Recover a supported incident.** Evaluate bounded observations, identify a supported condition, and present a recovery plan. For the Start path, verify SQLite read-only once writers have stopped, then prepare a fresh Start plan. Validate and claim the exact plan once after approval, execute it, verify independently and record the durable result. A decline is recorded only if closure can be persisted. Failure or uncertainty does not trigger an automatic retry. Force-stop, when needed, requires its own approval before a separate Start plan.

[Full requirements and alternative flows](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/samy/Samy_Midterm_Requirements_UseCase_Review_v2.md) · [Editable use-case source](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/samy/Samy_Midterm_UseCase_P3R2.dot)

<details>
<summary><strong>View the use-case diagram</strong></summary>

![UML use-case diagram showing the booking user and operator flows](https://raw.githubusercontent.com/1UsamaShmasneh1/Rivive_Shield/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/samy/Samy_Midterm_UseCase_P3R2.svg)

</details>

## System design

| Component | Responsibility |
| --- | --- |
| **Booking target** | Browser interface, independent C++ booking backend, and SQLite booking storage. |
| **Desktop controller** | wxWidgets operator interface, bounded monitoring and rule-based diagnosis. |
| **Recovery and verification** | Exact-plan approval and claim, bounded control of one owned target, independent post-action verification. |
| **Incident repository** | Durable incident decisions and history; not the booking store. |

The design uses repositories to separate persistence from the application and a finite state machine to make transitions and uncertain outcomes reviewable.

| Design artifact | Evidence |
| --- | --- |
| Architecture and trade-offs | [Architecture](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/e5002079689f1c68af8a612666fde0b2eed92e84/ARCHITECTURE_SECTION_EN.md) · [Design decisions](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/shehab/DESIGN-REVIEW-INTEGRATION.md) |
| UC-01 sequence | [Sequence diagram and source](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md#2-sequence-diagram--uc-01-aligned-with-samy-7f4ef96--p3-r2-state-policy) |
| Class UML · Booking and incident | [Booking](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/booking_exact.svg) · [Incident](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/incident_exact.svg) |
| Class UML · Monitoring and process | [Monitor](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/monitor_exact.svg) · [Process](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/process_exact.svg) |
| Class UML · Recovery and presentation | [Recovery](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/recovery_exact.svg) · [UI](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/ui_exact.svg) · [Value types](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/diagrams/rendered/values_exact.svg) |
| Design verification | [Class-source audit](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/CLASS_SOURCE_AUDIT.md) · [PR #8 and #9 technical review](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/PR-8-AND-9-TECHNICAL-REVIEW.md) |

## Acceptance and evidence

| Evidence | Result or status |
| --- | --- |
| [Traceability and 12 acceptance procedures](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md) | **Planned / Not Run.** The procedures document setup, steps and observable expected outcomes. |
| [Windows feasibility and limits](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/FEASIBILITY_EVIDENCE_AND_LIMITS.md) | Existing setup and bounded component checks support feasibility, not integrated acceptance. |
| [Design validation and development-time AI-use record](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/shehab/DESIGN-REVIEW-INTEGRATION.md) | The product uses deterministic rules. The documentation records separate development-time AI assistance and review. |

## Backlog and work status

[Open the live Trello backlog](https://trello.com/b/GeLevegk/riviveshield) · [Midterm delivery checklist](https://trello.com/c/89GvPD42)

| Board state | How to read it |
| --- | --- |
| **In Progress** | Work or design review is active; this does not establish implementation or acceptance. |
| **Ready** | The task is queued for work or integration. A draft PR or a local check does not mean the task has been accepted. |
| **Midterm Submission** | A separate track for evidence, review and delivery. Documentation approval does not certify runtime behavior or a Moodle upload. |

## Team and contributions

| Contributor | Midterm contribution | Evidence |
| --- | --- | --- |
| **Usama Shmasneh** · Team lead | Proposal and scope, review coordination, and delivery integration | [Proposal](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/PROPOSAL-REVIEW.md) · [Reviewed evidence revision](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/d61029f71765ead5d22e827bf5b3a8fcd95f6167) |
| **Samy Mansour** | User stories, acceptance criteria, UC-01 and the use-case diagram | [Merged PR #10](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/10) |
| **Ameen Abd Allader** | Architecture, seven class-diagram views and feasibility limits | [Merged PR #8](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/8) |
| **Shehab Shehab** | Design decisions and alternatives, review evidence and the AI-use record | [Merged PR #9](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/9) · [Integration](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/shehab/DESIGN-REVIEW-INTEGRATION.md) |
| **Yazan Ganem** | UC-01 sequence, acceptance matrix and test procedures | [Authored revision](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/24c86b6fa5dd70d5ce166c945d402e9fc4487712) · [Reviewed procedures](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md) |
| **Rawaa Hagrs** | Operator-screen concept and redesign, report integration and navigation review | [Approved sketch](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/docs/midterm/diagrams/rawaa-main-screen-uc01-review.svg) · [Delivery evidence](https://trello.com/c/BVUaBM6f) |
