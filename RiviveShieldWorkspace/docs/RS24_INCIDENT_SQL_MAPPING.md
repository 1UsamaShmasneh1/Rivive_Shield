# RS-24 Incident SQL mapping notes

**Status: proposal only; NOT APPROVED.** This document records SQL mapping constraints observed in revision `64de5872cf3b97319e60c0d2f0c08e20ac8f2990` and requirements for a future repository. It does not approve the candidate schema/migration or establish missing Incident contract fields. The isolated codec does not open SQLite; no Incident SQL mapping or transaction described here is implemented.

Reviewed sources:

- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp`
- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql`
- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/docs/TERMINATION_REPOSITORY_MAPPING.md`
- `docs/RS24_INCIDENT_CODEC_PROPOSAL.md`

The pinned C++ header calls itself a review candidate, not the frozen P3-R2 contract (`p3_draft.hpp:2-3`). The termination mapping calls itself a candidate delta from frozen revision `406ab2d` (`TERMINATION_REPOSITORY_MAPPING.md:1-3`), and the SQL schema says it is not an approved schema or migration (`incident_proposed.sql:1`). Nothing below removes that provenance conflict or should be treated as approval.

## Proposed SQLite schema v1 and migration boundary — NOT APPROVED

The reviewed SQL file is a fresh-database proposal. Proposed v1 would initialize only an empty Incident database, transactionally creating the Incident tables, indexes, triggers, and a schema-version marker; every connection must enable foreign keys before transactions. A v1 initializer must refuse to overwrite, reinterpret, or silently migrate a non-empty database, an unknown schema version, or a newer version. A future version change would require a separately reviewed, numbered, atomic migration with explicit preconditions and rollback/failure behavior. No migration from another schema, Booking schema sharing, retention policy, journal mode, or power-loss durability policy is authorized by this proposal. The version marker and these startup rules are additions requiring approval; the current SQL says schema_version/migrations and durability policy are not established (`incident_proposed.sql:235-236`).

Schema v1 would preserve the proposed normalized table model (`incident_proposed.sql:4-128`), while adding explicit ordering columns described below. Keep this additive schema proposal separate from the C++ `IncidentRecord`; do not add C++ members or claim compatibility until the contract and migration are approved.

## SQL-only values and required sources

| SQL value | Contract-derived source or proposed encoding | Missing source / decision |
|---|---|---|
| `incidents.target_key` (`incident_proposed.sql:4,6-18`) | SQL-only identity for the immutable configured target/session lineage; never add it to JSON or infer it from mutable evidence. | `SqliteConfiguration` contains path, busy timeout, and open mode, not target identity/canonical configuration (`p3_draft.hpp:105-109`). The stable identity input, canonical byte encoding, digest/key format and validation are unspecified (`incident_proposed.sql:205-211`). A versioned canonical identity plus digest is only a proposal. **BLOCKED; no synthesized key.** |
| `rule_audits.audit_id` (`incident_proposed.sql:110-115`) | SQL-only identity for one `RuleAudit` occurrence; preserve the complete value in canonical metadata. | `RuleAudit` has no ID (`p3_draft.hpp:481-486`). Stable allocation across retries, reorder/reopen, collision handling and relation to ordinal are unspecified. **PENDING APPROVAL; do not synthesize an ID.** |
| `verification_batches.verification_id` (`incident_proposed.sql:101-109`) | SQL-only identity for one `VerificationBatch` occurrence; preserve its complete value in canonical metadata. | `VerificationBatch` has no ID (`p3_draft.hpp:565-571`). Stable allocation, retry/reorder/reopen semantics and collision handling are unspecified. **PENDING APPROVAL; do not synthesize an ID.** |
| `verification_batches.checked_at_ms` (`incident_proposed.sql:101-109`) | Proposed SQLite INTEGER UTC epoch milliseconds. | The C++ batch has only `attemptId`, three outcomes and `evidence` (`p3_draft.hpp:565-571`); it has no check timestamp. Do not substitute current time, max evidence time, or attempt time. Source and consistency rule **BLOCKED**. |
| `accepted_events` (`incident_proposed.sql:116-120`) | `event_id` may correspond to each exact `IncidentRecord.acceptedEventIds` string (`p3_draft.hpp:580-588`). | The aggregate has IDs only; it has no event payload, canonical hash input or acceptance time. The schema's `canonical_payload_hash` and `accepted_at_ms` cannot be reconstructed from an ID. Payload source, hash definition and clock are **PENDING APPROVAL**; do not hash the ID as a substitute or invent timestamps. |
| `incidents.closed_at_ms` (`incident_proposed.sql:14-16`) | Proposed nullable signed UTC epoch milliseconds, SQL `NULL` while open. | No corresponding C++ field or specified closure clock/derivation exists (`p3_draft.hpp:515-525,580-588`). Transition/source policy **PENDING APPROVAL**; do not infer it from latest evidence or local wall clock. |
| `incidents.unresolved_effects` (`incident_proposed.sql:15-16`) | Proposed exact SQL integer `0` or `1`; SQL-only, not a JSON/C++ field. | No exhaustive derivation from attempts/executions is specified. The effect rule and reconciliation policy are **PENDING APPROVAL**; never trust a caller value or infer it from one status alone. |

## Explicit collection ordering — proposed schema change, NOT APPROVED

SQL row order is undefined and cannot reconstruct C++ vector order. Add a non-negative, unique-per-parent `ordinal` to each order-sensitive persisted collection: `evidence`, `plans`, `approvals`, `rule_audits`, `attempts`, `prepared_attempt_terminations`, `execution_observations`, `verification_batches`, and `accepted_events`. Add an `ordinal` to `plan_evidence` to preserve each plan's `evidenceRefs` order. Preserve order inside `RuleAudit.evidenceRefs` and `VerificationBatch.evidence` with their full metadata representation or an equally explicit ordered relation; no decoder may sort by IDs or timestamps. Exact names/types/constraints and whether these columns suffice for the approved aggregate remain **PENDING APPROVAL**. The candidate schema has no such ordinal columns (`incident_proposed.sql:19-128`), including for `plan_evidence`.

**Planned reopen/order test — NOT RUN:** write a synthetic aggregate with deliberately non-sorted, distinct members and reference lists; close and reopen the database; load it and compare every vector and nested reference sequence byte-for-byte/order-for-order with the original codec record. Also issue reads without `ORDER BY` in a test fixture to ensure repository code explicitly orders by the approved ordinal rather than relying on SQLite iteration order. Do not treat the JSON history snapshot as a substitute for approved normalized-row ordering or validation.

`record_history` is proposed as an immutable full snapshot of its exact committed version (`incident_proposed.sql:122-128,206-208`). On read, verify snapshot `incident.id` and `recordVersion` against the row keys. A historical snapshot must never include later termination events. Reject malformed/mismatched history without repair, deletion or dispatch authority; snapshots remain archival evidence, not execution authorization.

## SQLite INTEGER storage bounds and checked conversions

SQLite `INTEGER` is signed 64-bit: **-9,223,372,036,854,775,808 through 9,223,372,036,854,775,807**. C++ `Version` is `std::uint64_t` (`p3_draft.hpp:23`), so it must be checked against `INT64_MAX` before binding or converting a read; values above it cannot be represented. For every integer column: validate source range before `sqlite3_bind_int64`, validate SQL NULL separately, and check destination bounds before conversion after `sqlite3_column_int64`. Never wrap, clamp, round, parse through `double`, or silently accept overflow. Timestamp conversion must use integral UTC milliseconds; codec JSON integers remain exact decimal integers.

| Table / column(s) | Required checked conversion |
|---|---|
| `incidents.record_version`, `incident_revision` (`incident_proposed.sql:9-10`) | Positive `Version`, `<= INT64_MAX`, on bind and read. |
| `incidents.detected_at_ms`, `closed_at_ms` (`:13-16`) | Exact signed epoch milliseconds within source duration-rep and int64 bounds; `closed_at_ms` nullable only under an approved rule. |
| `incidents.unresolved_effects` (`:15`) | Exact value 0 or 1. |
| `evidence.observed_at_ms` (`:19-25`) | Exact signed UTC milliseconds. |
| `plans.plan_revision`, `created_at_ms`, `expires_at_ms` (`:27-36`) | Positive revision `<= INT64_MAX`; timestamps exact signed milliseconds. |
| `approvals.plan_revision`, `incident_revision`, `decided_at_ms` (`:44-51`) | Both revisions positive and `<= INT64_MAX`; timestamp exact signed milliseconds. |
| `attempts.plan_revision`, `prepared_at_ms`, nullable `dispatch_claimed_at_ms` (`:53-62`) | Revision positive and `<= INT64_MAX`; exact timestamps; SQL NULL iff optional claim time absent. |
| `dispatch_claims.expected_record_version`, `claimed_at_ms` (`:64-68`) | Expected version positive and `<= INT64_MAX`; exact signed timestamp. |
| `prepared_attempt_terminations.terminated_at_ms`, `expected_record_version` (`:70-75`) | Exact signed milliseconds; expected version positive and `<= INT64_MAX`. |
| `execution_observations.finished_at_ms` (`:95-100`) | Exact signed UTC milliseconds. |
| `verification_batches.checked_at_ms` (`:101-109`) | Exact signed UTC milliseconds; source remains missing. |
| `rule_audits.evaluated_at_ms` (`:110-115`) | Exact signed UTC milliseconds. |
| `accepted_events.accepted_at_ms` (`:116-120`) | Exact signed UTC milliseconds; source remains missing. |
| `record_history.record_version`, `committed_at_ms` (`:122-128`) | Positive version `<= INT64_MAX`; exact timestamp from a selected repository clock, which is not yet specified. |
| Proposed `ordinal` columns | Non-negative integer within SQLite int64 range; reject overflow and duplicate ordinal per parent. |

All rows above describe proposed mappings, not approval of the candidate schema. Validate all constraints before mutation and reject out-of-range inputs without changing stored data.

## Prepared termination and dispatch transaction requirements

Usama's requested Prepared-attempt termination rules are recorded as requirements, not implemented here. `terminatePreparedAttempt` receives its termination time from the coordinator as `UtcTime now`; do not introduce a repository clock, Session parameter, state, reason, or public API. The transaction must use `BEGIN IMMEDIATE`, verify incident ownership/open status, Prepared status, no dispatch claim and expected record version, and accept only `PlanCancelled`, `PlanInvalidated`, `PlanExpired`, or `ControllerRestart`. It must preserve status, `incidentRevision` and unresolved blockers, increment only `recordVersion`, and persist the termination plus immutable history snapshot atomically. Same-reason retry returns the original receipt; different reason conflicts. No success receipt on uncertain COMMIT.

Before any future dispatch authorization, claim persistence, the reviewed state transition, and the exact immutable `record_history` snapshot must be committed in one transaction. Only after confirmed COMMIT may the coordinator receive authority to invoke the external action; failure or uncertain commit blocks dispatch and requires safe reload/reconciliation, never blind retry. This is a required transaction invariant, not permission to connect `claimDispatch` to SQLite now.

Before granting dispatch authority, the repository must prove that a complete authorized attempt result and its following full history snapshot can be durably stored. It must not delete/truncate history or discard an already authorized result to meet the codec's proposed 1,048,576-byte limit. A reservation, bounded result contract, or other capacity proof and its lifecycle are **PENDING APPROVAL**. If the result/snapshot cannot be guaranteed to fit and persist, fail closed before dispatch authorization; never return a success-shaped receipt. The relevant schema delegates JSON limits and metadata validation to C++ (`incident_proposed.sql:205-236`), but specifies no capacity reservation mechanism.

**Planned transaction/recovery tests — NOT RUN:** (1) inject immutable-history snapshot write failure and assert rollback/no dispatch authority; (2) make COMMIT outcome uncertain and assert no success receipt or dispatch, then reconcile only from durable record+history; (3) restart after a committed claim and assert the attempt is not replayed, while an unreadable/inconsistent record blocks action. These tests are future repository tests, not present codec tests.

## Current implementation boundary and open decisions

The standalone JSON codec does no SQL access, history writes, dispatch claims or termination transactions. There is no `SqliteIncidentRepository`; termination and dispatch persistence remain **BLOCKED** by the candidate-schema provenance, unresolved SQL-only values/IDs, unapproved ordering and migration details, and unproven result/history capacity. No `claimDispatch` SQLite connection, full Incident persistence, or W26 completion is implemented or claimed. All proposals above require review; they do not silently approve missing policy.
