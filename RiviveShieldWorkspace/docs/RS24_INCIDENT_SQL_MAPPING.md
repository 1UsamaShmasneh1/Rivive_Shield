# RS-24 Incident SQL mapping notes

**Status: implementation guidance proposal; unresolved mappings block Incident persistence.** This document describes constraints observed in the reviewed revision `64de5872cf3b97319e60c0d2f0c08e20ac8f2990` and the isolated JSON codec. It does not approve the candidate schema/migration or establish missing Incident contract fields. The codec does not open SQLite, and no SQLite mapping described here is implemented.

Reviewed sources:

- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp`
- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql`
- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/docs/TERMINATION_REPOSITORY_MAPPING.md`
- `docs/RS24_INCIDENT_CODEC_PROPOSAL.md`

The pinned schema labels itself a review candidate, not an approved schema/migration (`incident_proposed.sql:1`); the pinned C++ header is also a review candidate (`p3_draft.hpp:2-3`). Do not treat this mapping note as approval.

## SQL-only values and required source

| SQL value | Candidate source/encoding | Validation and unresolved mapping |
|---|---|---|
| `verification_batches.checked_at_ms` (`incident_proposed.sql:101-109`) | SQLite INTEGER in UTC epoch milliseconds, matching schema comment `:3`. | `VerificationBatch` has only `attemptId`, three outcomes, and `evidence` (`p3_draft.hpp:565-571`); no batch check timestamp exists. Do not silently use the maximum evidence timestamp, current clock, or attempt time. An approved event-time source and consistency rule are required before writes. Validate any chosen signed millisecond value against SQLite's signed 64-bit range before bind and on read. **BLOCKED: source absent from C++ aggregate.** |
| `accepted_events.event_id` (`incident_proposed.sql:116-120`) | Candidate one-to-one with each `IncidentRecord.acceptedEventIds` string, stored as SQLite TEXT. Preserve the exact ID bytes after strict UTF-8 validation; do not change existing IDs or enforce the proposed new-ID pattern until generators are verified. | The aggregate carries IDs only (`p3_draft.hpp:580-588`); there is no event payload or event time. The schema also requires `canonical_payload_hash` and `accepted_at_ms`, but neither can be reconstructed from an ID. Do not hash the ID as a substitute for payload or invent acceptance time. The event payload source, canonical hash input/algorithm, and acceptance clock are **PENDING APPROVAL**. |
| `incidents.target_key` (`incident_proposed.sql:4,6-18`) | SQL-only TEXT identity for one immutable configured target/session lineage; never read it from codec JSON. A versioned, length-delimited canonical identity plus cryptographic digest is only a candidate, not a selected rule. | The `SqliteConfiguration` contains database path, busy timeout, and open mode (`p3_draft.hpp:105-109`), not the target/session identity or canonical configuration bytes. Source identity, byte encoding, key length, digest format and validation input are unresolved (`incident_proposed.sql:205-211`). Do not infer identity from mutable evidence or introduce a C++ field/API. **BLOCKED.** |
| `rule_audits.audit_id` (`incident_proposed.sql:110-115`) | SQL-only stable identifier for a `RuleAudit` occurrence; candidate derivation could use incident identity, stable occurrence identity and canonical audit bytes. Store `metadata_json` as a lossless representation and verify it against the aggregate. | `RuleAudit` has no ID (`p3_draft.hpp:481-486`). No stable occurrence key, ordinal immutability rule, hash/encoding, collision handling or reorder semantics are approved. Do not synthesize arbitrary IDs, overwrite rows, or add a C++ field. **PENDING APPROVAL.** |
| `verification_batches.verification_id` (`incident_proposed.sql:101-109`) | SQL-only stable identifier for a `VerificationBatch` occurrence; candidate derivation could include its associated attempt and canonical batch bytes. Store and verify exact metadata. | `VerificationBatch` has no ID (`p3_draft.hpp:565-571`). Stable identity across retries/reordering/reopen, ordinal semantics and collision handling are unresolved. Do not synthesize an ID or add a C++ field. **PENDING APPROVAL.** |
| `incidents.closed_at_ms` (`incident_proposed.sql:14-16`) | Nullable signed UTC epoch milliseconds; SQL `NULL` while the incident remains open. | No closure timestamp exists in `Incident`/`IncidentRecord` (`p3_draft.hpp:515-525,580-588`). The authorized transition and exact time source/reconstruction rule are not specified. Do not derive from the latest evidence or local wall clock without approval. **PENDING APPROVAL.** |
| `incidents.unresolved_effects` (`incident_proposed.sql:15-16`) | Schema constrains the INTEGER to `0` or `1`. It is SQL-only, not a JSON/C++ field. | No exhaustive derivation from attempts/executions exists in the codec contract. Derive only using an approved state/effect rule; validate reads as exactly 0 or 1. Never trust a caller-provided value. **PENDING APPROVAL.** |

## Reconstructing meaningful vector order

The C++ aggregate contains order-sensitive vectors for evidence, plans, approvals, rule audits, attempts, prepared terminations, executions, verifications and accepted event IDs. The candidate relational schema has no explicit ordinal column for these collections; `plan_evidence` is keyed by its references and therefore does not preserve evidence-reference order (`incident_proposed.sql:19-128`). SQL row iteration order is not a contract and must never be used as vector order.

Candidate approach, **PENDING APPROVAL**: use the exact same-version `record_history.canonical_record_json` snapshot to recover vector order, while loading and validating relational rows as the normalized record state. Require row/snapshot equality and reject missing, duplicate or inconsistent members. The snapshot is archival evidence, never authority to execute; it must not override guards or serve as a competing mutable source. Alternatively, an approved schema may persist explicit ordinal columns. Until one approach is approved, exact order-preserving reconstruction from normalized tables alone is impossible; do not sort by IDs or timestamps as a substitute.

The existing history table stores `(incident_id, record_version, canonical_record_json)` (`incident_proposed.sql:122-128`) and describes full aggregate snapshots (`:206-208`). A read must verify snapshot `incident.id` and `recordVersion` against the history row keys. Historical snapshots contain only their committed version; never graft later terminations into earlier history. Reject malformed or mismatched snapshots without repair, deletion or dispatch authority.

## SQLite INTEGER conversion and overflow boundaries

SQLite `INTEGER` is a signed 64-bit value: **-9,223,372,036,854,775,808 through 9,223,372,036,854,775,807**. C++ `Version` is `std::uint64_t` (`p3_draft.hpp:23`), so positive values above `INT64_MAX` cannot be represented in SQLite INTEGER even though they fit in C++. Before every bind, range-check in the source type; after every read, range-check before converting to the C++ destination. Never cast/wrap, clamp, round, parse through `double`, or report success after an overflow. Reject out-of-range values without mutating data.

| Table / column(s) | C++/storage value and conversion requirement |
|---|---|
| `incidents.record_version`, `incidents.incident_revision` (`:9-10`) | C++ unsigned `Version`; require positive per schema and `<= INT64_MAX` on bind/read. |
| `incidents.detected_at_ms`, `incidents.closed_at_ms` (`:13-16`) | UTC epoch milliseconds from signed integral duration representation; exact signed integer, within both the C++ duration-rep and SQLite int64 range. `closed_at_ms` may be SQL `NULL`. |
| `incidents.unresolved_effects` (`:15`) | Exact integer 0 or 1 only. |
| `evidence.observed_at_ms` (`:19-25`) | Exact UTC epoch milliseconds; signed-int64 range check. |
| `plans.plan_revision`, `plans.created_at_ms`, `plans.expires_at_ms` (`:27-36`) | Revision is unsigned `Version`, positive and `<= INT64_MAX`; timestamps are exact signed epoch milliseconds. |
| `approvals.plan_revision`, `approvals.incident_revision`, `approvals.decided_at_ms` (`:44-51`) | Revisions must fit positive SQLite int64; timestamp exact signed epoch milliseconds. |
| `attempts.plan_revision`, `attempts.prepared_at_ms`, nullable `attempts.dispatch_claimed_at_ms` (`:53-62`) | Revision positive and within int64; timestamps signed exact milliseconds; optional claim time maps to SQL `NULL` only when absent. |
| `dispatch_claims.expected_record_version`, `claimed_at_ms` (`:64-68`) | Expected C++ `Version` must fit positive int64; claim time signed epoch milliseconds. |
| `prepared_attempt_terminations.terminated_at_ms`, `expected_record_version` (`:70-75`) | Termination time signed milliseconds; expected `Version` positive and `<= INT64_MAX`. |
| `execution_observations.finished_at_ms` (`:95-100`) | Exact signed UTC epoch milliseconds. |
| `verification_batches.checked_at_ms` (`:101-109`) | Exact signed UTC epoch milliseconds, but source field is missing; no write until resolved. |
| `rule_audits.evaluated_at_ms` (`:110-115`) | Exact signed UTC epoch milliseconds. |
| `accepted_events.accepted_at_ms` (`:116-120`) | Exact signed UTC epoch milliseconds, but acceptance-time source is missing; no fabricated timestamp. |
| `record_history.record_version`, `committed_at_ms` (`:122-128`) | Record version positive and within int64; commit time exact signed epoch milliseconds from one explicitly selected repository clock. The schema does not otherwise define that clock. |

Every row above follows candidate schema constraints; apply `sqlite3_bind_int64`/`sqlite3_column_int64` only after checked conversion. Validate nullable columns explicitly before interpreting them. JSON integer handling remains exact decimal integer parsing; floats are not permitted for integer fields. Fields stored inside JSON TEXT are validated by the isolated codec, not silently coerced by SQLite affinity.

## Current implementation boundary

The standalone JSON codec performs no SQL access, history writes, dispatch claims, or termination transaction. Prepared-attempt termination is **BLOCKED**: this branch has no Incident repository, the pinned SQL schema is explicitly a candidate, target/audit/verification/accepted-event mappings remain unresolved, and a transaction cannot append a confirmed immutable history snapshot through an approved repository path. Do not return or simulate a successful termination receipt. No claimDispatch/SQLite connection, full Incident persistence, or W26 completion is implemented or claimed.
