# Midterm technical review — PR #8 and PR #9

Review evidence for the [submission checklist](https://trello.com/c/89GvPD42) and the [unified report](MIDTERM-REPORT-REVIEW.md). These notes are not a GitHub approval, a merge, or a claim of implementation or acceptance testing.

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

**Before approval:** Treat macOS classes and smoke findings as historical, not as active targets or acceptance obligations; the active milestone is Windows x64. In the report captions distinguish the copied architecture figure’s historical “DRAFT / Mac pending” banner from current scope, without rewriting the archived drawing. The PR lists Usama and Shehab as reviewers; no formal review was submitted at the checked revision.

## PR #9 — design rationale and AI-use log

[Current PR head `091a307`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/091a307fdb0e5e4da7d3306755003eed232e539d) · [historical design-review baseline `7412e13`](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/7412e13c06c175bec29077a65d8221642b851bbf) · [PR #9](https://github.com/1UsamaShmasneh1/Rivive_Shield/pull/9). The Repository Pattern and explicit incident-state design are consistent with the adopted architecture. The [review integration copy](shehab/DESIGN-REVIEW-INTEGRATION.md) preserves the PR's original speed and cost wording as the owner's chosen design rationale; it is not measured evidence. Earlier wording recommendations on these claims are superseded.

1. Describe reproducibility under the same evidence, ruleset version, plan inputs and evaluation context, including time where relevant.
2. Keep development-tool use distinct from the absence of runtime AI. Confirm actual tool use, human-review evidence and input categories with contributors rather than guessing.
3. Preserve operator approval and ownership gates and label RS-25 as not runtime-verified.

**Review status (8 December 2026):** No formal GitHub review is recorded on PR #9. The [change since the design-review baseline](https://github.com/1UsamaShmasneh1/Rivive_Shield/compare/7412e13c06c175bec29077a65d8221642b851bbf...091a307fdb0e5e4da7d3306755003eed232e539d) updates only §3 disclosures; the design rationale and speed/cost wording are unchanged. Keep the integrated disclosure log as the submission reference: it includes Yazan’s confirmed Gemini tool and the linked Rawaa artifact; do not replace it with the PR copy. The outstanding decision is Usama’s formal review of the exact current head `091a307`, not a repeat review of the unchanged architecture.

## Closeout order

1. Obtain the outstanding independent reviews on the exact corrected revisions; re-check the rendered paths if those hashes change.
2. Keep the already approved proposal and screen sketch pinned. Verify the final report/README navigation, forum evidence, contributor evidence and submission checks at a single candidate.
3. Freeze a final SHA only after the owner’s final decision. Do not represent checklist moves or this review as individual course submissions.
