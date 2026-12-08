# Midterm technical review — PR #8 and PR #9

Review evidence for the [submission checklist](https://trello.com/c/89GvPD42) and the [unified report](MIDTERM-REPORT-REVIEW.md). These notes record technical review and subsequent merge outcomes. They do not establish implementation or acceptance testing.

## PR #8 — architecture and class diagrams

[Exact PR head `5cfc96c`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/5cfc96c06ffb3955caaa98698ab87c94efc9b280) · [PR #8](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/8). The seven authoritative PlantUML files plus the reviewed header, catalog and behavior gates were found byte-identical to the corresponding files in the adopted P3-R2 sources at `2f9267f`. On this exact PR head, a source-to-render check additionally compared every declared class/interface/enum block and all literal member lines with the corresponding Graphviz DOT and per-node text in its checked-in SVG:

| Slice | Declared nodes | Member lines | Explicit relationship arrows in source and SVG |
| --- | ---: | ---: | ---: |
| Booking | 11 | 57 | 1 |
| Incident | 19 | 134 | 2 |
| Monitor | 6 | 75 | 1 |
| Process | 6 | 47 | 4 |
| Recovery | 5 | 34 | 0 |
| UI | 7 | 69 | 2 |
| Values | 14 | 73 | 0 |
| **Total** | **68** | **489** | **10** |

No missing nodes or literal member rows were found. The nine generalizations and the explicit composition `IncidentRecord "1" *-- "0..*" PreparedAttemptTermination` are present; the Edge DOT points the diamond at the owning record, and the SVG includes a filled diamond and both multiplicities. This check covers the explicit declarations, literal signatures and drawn relationships only; it does not infer unstated associations or prove UI/runtime behavior. PlantUML and the pinned contracts remain authoritative.

**Disposition:** Usama adopted the team review for PR #8 only, in place of a separate Shehab review, and the exact head was merged ([merge `e500207`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/e5002079689f1c68af8a612666fde0b2eed92e84)). Historical macOS labels remain archival; the active scope is Windows x64.

### Submission-level review of Ameen’s architecture synthesis

Reviewed the architecture and feasibility text as merged at `e500207` against the pinned P3-R2 contracts at `2f9267f`. Rechecked Git blob identities for all seven PlantUML slices, the declaration header, the exact catalog and the behavior gates: 10/10. The existing render audit above covers attributes and methods as literal member rows and the explicitly drawn relationships; it does not attest to inferred UML semantics.

| Review area | Result against the adopted contract |
| --- | --- |
| Booking and storage | The browser/React and independent C++ backend use the booking repository; the booking and incident stores remain separate. Creation uses one transaction for idempotency and overlap prevention. This is a design claim, not SQLite runtime evidence. |
| UI and shutdown | The UI publishes or consumes view data and queues commands; it does not wait on the capture or database path. Controller shutdown stops capture and joins the worker without stopping the booking app. |
| Observation | Only bounded localhost metadata is retained. Missing/incomplete/lost evidence stays uncertain; HTTP alone does not establish a target’s ownership or authorize force-stop. |
| Recovery | Force-stop requires manual intent and explicit approval for the proven-owned target. The SQLite check must verify that all writers have stopped; a later start needs fresh approval, and recovery requires later functional evidence. A durable dispatch claim is not evidence that the action happened. |
| Platform and feasibility | Windows x64 is the active midterm scope; macOS smoke work and the figure’s Mac banner are historical. Syntax and prototypes are not acceptance, and local behavior does not establish Oracle operation. |

This is a separate assisted technical review for the submission. It does not replace Ameen’s personal verification, demonstrate what any teammate entered into an AI tool, or grant final approval. The historical PR files were preserved.

## PR #9 — design rationale and AI-use log

[Approved PR head `091a307`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/091a307fdb0e5e4da7d3306755003eed232e539d) · [historical design-review baseline `7412e13`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/7412e13c06c175bec29077a65d8221642b851bbf) · [PR #9](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/9). The Repository Pattern and explicit incident-state design are consistent with the adopted architecture. The [review integration copy](shehab/DESIGN-REVIEW-INTEGRATION.md) preserves the PR's original speed and cost wording as the owner's chosen design rationale; it is not measured evidence. Earlier wording recommendations on these claims are superseded.

1. Describe reproducibility under the same evidence, ruleset version, plan inputs and evaluation context, including time where relevant.
2. Keep development-tool use distinct from the absence of runtime AI. Confirm actual tool use, human-review evidence and input categories with contributors rather than guessing.
3. Preserve operator approval and ownership gates and label RS-25 as not runtime-verified.

**Disposition (8 December 2026):** Usama approved exact head `091a307`, subsequently merged ([merge `d54343b`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/d54343bbad2b8f3ce2380bcbb3251e2bf40177ed)). The [change since the historical review](https://github.com/1UsamaShmasneh1/Rivive_Shield/compare/7412e13c06c175bec29077a65d8221642b851bbf...091a307fdb0e5e4da7d3306755003eed232e539d) is limited to §3 disclosures. The integrated disclosure log remains the submission reference because it includes Yazan’s confirmed Gemini tool and Rawaa’s linked artifact. This does not grant final package or runtime acceptance.

## Closeout order

1. Keep the merged PR #8 and #9 decisions separate from the open contributor verification and permitted-input evidence. Recheck the rendered paths if the pinned source changes.
2. Keep the already approved proposal and screen sketch pinned. Verify the final report/README navigation, forum evidence, contributor evidence and submission checks at a single candidate.
3. Freeze a final SHA only after the owner’s final decision. Do not represent checklist moves or this review as individual course submissions.
