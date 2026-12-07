# Rivive Shield: Midterm Project Proposal

**7 December 2026 · Final-review candidate · P3-R2**

## 1. Problem and need

When a study-room booking application stops responding or returns inconsistent signals, an error message alone does not tell the operator what failed, whether an intervention is safe, or whether service was restored. The operator needs evidence tied to the application’s state, control over changes and a way to verify the result.

## 2. Proposed solution

Rivive Shield is a C++ desktop controller for one independent booking application in a controlled lab. It collects bounded observations, uses predefined rules for supported cases, presents the evidence and a proposed recovery, and executes a supported action only after explicit operator approval. It independently checks the outcome and records the incident. Insufficient or unreliable evidence stays inconclusive. This proposal can evolve as the team learns from the experiments and reviews any changes to the approved design.

## 3. Users and stakeholders

The operator needs an understandable diagnosis, control over actions and an auditable outcome. The booking user needs to make bookings using synthetic data. The team needs stable contracts, clear ownership and reproducible checks. The lecturer needs traceable evidence of the requirements, design decisions and actual contributions.

## 4. Current approach and alternatives

Manual inspection and retesting are suitable for one-off incidents and offer direct control, but the operator must assemble the evidence and record the outcome. Monitoring and alerting tools can surface anomalies; action approval and independent verification depend on the workflow configured around them. Rivive Shield is worth evaluating where a small lab needs evidence, approval and verification recorded together. It is not meant to replace general-purpose monitoring. Whether operators find it easier to use remains a hypothesis.

## 5. Goal, objectives and measures

The goal is to help an operator make and verify an evidence-based recovery decision without unintended changes. Plan at least 10 documented integrated runs across the reviewed RS-05 normal, failure and inconclusive scenarios. Record expected classification, allowed action and verification evidence before each run; compare them with observed results. Targets: zero state-changing actions without approval, zero duplicate executions for an approval, and zero loss of valid test data. 7 December 2026 was the original preparation target, not a record of completion. The [acceptance procedures](../../RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md) are planned and not run; integrated evaluation date and allocation remain unconfirmed.

### Observation limits are not performance claims

RS-07 accepted 2,000 ms and 40,960 reassembled HTTP response bytes at the design level. Above a bound, the evidence is inconclusive; the bound never authorizes an action. These reference limits and the bounded Windows experiments do not establish integrated latency, throughput or recovery acceptance.

## 6. First version and boundaries

The MVP tests whether an operator can trace a supported local failure from evidence to a separately approved action and a verified result. Evaluate it using predeclared outcomes in the run log and an operator walkthrough. The local target is Windows x64 with Visual Studio, CMake and vcpkg. The design separates the wxWidgets controller from the booking application’s React interface, C++ backend and SQLite store. Initial observation is limited to supported local serial HTTP/1.1 traffic with synthetic data.

### Deferred and excluded

Booking cancellation, additional scenarios and possible Oracle hosting are deferred beyond this local milestone. The scope excludes unauthorized monitoring, HTTPS decryption, arbitrary command execution, and modifying bookings as a shortcut to recovery.

## 7. Feasibility, constraints and risks

Existing setup, smoke checks and bounded experiments support feasibility on Windows x64. Earlier macOS experiments are historical evidence, not a current acceptance target. Risks include missing observations, process attribution, capture permissions, inconsistent workstation setup, data protection and limited team time. Keep unsupported evidence inconclusive; use synthetic data, explicit approvals, independent outcome checks and reviewed contracts. Ameen’s [feasibility summary at 5cfc96c](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/5cfc96c/FEASIBILITY_EVIDENCE_AND_LIMITS.md) records historical Windows tooling and isolated feasibility checks. They do not prove integrated behavior, durability or acceptance. No new effort or budget estimate is asserted.

## 8. Value and AI

The project is educational and noncommercial. Its sustainable value is a documented lab exercise that the team can rerun and maintain; no revenue model is assumed. Version 1 has no AI model or AI-controlled recovery. Future AI-assisted explanation would first have to demonstrate value and be evaluated for validation, cost and privacy without granting action authority. AI used in development is tracked separately: actual tool, task, output used and human verification, with only public or fictitious data. Shehab’s [documented design alternatives and team AI-use record at 7412e13](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/7412e13/docs/midterm/shehab/DESIGN_DECISIONS_AND_AI_LOG.md) provide source evidence and remain subject to review. Web-based tools were used during development; none is required by the running product.

## 9. Open questions

Which RS-05 cases and repetitions will fill the 10-run plan, and when will integrated evaluation occur? Can an operator correctly interpret the evidence and recovery status in a walkthrough? Which workload and resource measurements should become future performance targets? What access, cost and safeguards would be required for Oracle hosting?

### Review and evidence

The candidate is aligned to [Samy’s US-01–US-03 and UC-01](samy/Samy_Midterm_Requirements_UseCase_Review_v2.md) and cross-referenced in the [unified review report](MIDTERM-REPORT-REVIEW.md). Approval of the exact proposal and the final main-screen sketch is still a human review step.

## References

- [17 November proposal](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/81ba5c3a6928a6c2dd46c1683e8e697e3e645716/docs/01-proposal-updated-2026-11-17.md)
- [Midterm requirements](https://trello.com/c/89GvPD42)
- [RS-05 scenarios](https://trello.com/c/oBygljPv)
- [RS-06 contracts](https://trello.com/c/3M4GExqE)
- [RS-07 architecture](https://trello.com/c/4xui3soD)
