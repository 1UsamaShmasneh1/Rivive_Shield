# RS-24 Incident SQLite v1 review and isolated test matrix

**Status: review artifact only; schema and mappings are NOT APPROVED.** No Incident repository, production database initialization, dispatch authorization, or W26 validation is implemented by this assignment. Tests use only exclusively created temporary SQLite files and synthetic rows. Executed on Windows 11 x64 with Python `3.14.10` (`64bit`) and SQLite `3.50.4`; result: **9 PASS, 0 FAIL, 9 total**.

## Provenance and contract comparison

- Baseline branch commit: `eab1a61db5bb7c5e9765b29e60498509e98f306a`; the preceding SQL mapping is `RiviveShieldWorkspace/docs/RS24_INCIDENT_SQL_MAPPING.md` lines 1-76 and Codec proposal is `RiviveShieldWorkspace/docs/RS24_INCIDENT_CODEC_PROPOSAL.md` lines 1-249. Both label Incident SQL choices/proposals unapproved. The mapping explicitly records unresolved SQL-only values, vector ordering, and capacity reservation (mapping lines 14-38, 64-76).
- Reviewed design revision `2f9267f23a058f3a6f6cdd29d240e6adf65129da` and source snapshot `64de5872cf3b97319e60c0d2f0c08e20ac8f2990` contain the same Git blobs for all three requested files. Exact paths and blob IDs at both revisions: `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp` — `60445ce1fe1975f005f97b7e3b1460de4d834cc5`; `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql` — `53940a71cae3c6d644879dddce8eee29acc59799`; `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/docs/TERMINATION_REPOSITORY_MAPPING.md` — `ae3ec95f72948b13007c573ed3df3e3cda8064fc`. Identical blob IDs prove byte-identical tracked file contents across those commits.
- The contract header says at `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:2-3` that it is a review candidate and not the frozen P3-R2 contract. The SQL says at `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:1` that it is a review candidate, not an approved schema/migration. The termination map says at `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/docs/TERMINATION_REPOSITORY_MAPPING.md:1-3` that it is a candidate delta from frozen revision `406ab2d74e72aa53fe066222dc06d407c6e09980`. Thus these reviewed design artifacts do not approve this new SQLite v1 schema.
- Contract-backed declarations in `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp`: `Version=std::uint64_t` and millisecond `UtcTime` at lines 23-24; `SqliteConfiguration` fields at 104-109; `RuleAudit` without an ID at 481-486; Incident value vectors at 515-525; optional attempt claim time at 536-545; `VerificationBatch` without ID/check time at 565-571; termination shape at 574-578; exact seven `IncidentRecord` fields at 580-588. The header labels itself a review candidate (lines 2-3), not a frozen contract. Missing fields are not permission to invent them.
- Candidate SQL layout and obligations are at `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:4-128,205-236`. It includes `target_key`, `closed_at_ms`, `unresolved_effects`, `verification_id`, `audit_id`, `checked_at_ms`, and accepted-event hash/time without corresponding C++ sources; it has no ordinal columns and states migration/durability policy is unestablished. Compare this review SQL against that candidate only; every extra v1 choice below is proposed.
- Prepared termination review requirements are at `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/docs/TERMINATION_REPOSITORY_MAPPING.md:5-9,11-14`: ownership/open/Prepared/no-claim/version guards; four reasons; recordVersion-only increment; same-transaction immutable history; no receipt on uncertain commit; no replay after restart. This mapping is a review candidate, not an approved SQLite v1 schema. It exists with the same Git blob at both cited commits.

## Proposed schema v1 — NOT APPROVED

`RiviveShieldWorkspace/docs/RS24_INCIDENT_SCHEMA_V1_REVIEW.sql` is a review-only fresh-database schema. Its differences from candidate `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql` are:

1. Adds an `incident_schema_version` row and SQLite `user_version=1`; neither a version marker nor migration protocol is approved by the source (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:235-236`).
2. Requires exclusive new-file creation in the caller, then uses TEMP-only preflight to reject nonzero `user_version` and any existing user schema object before persistent DDL. It sets foreign keys before initialization, then begins the schema transaction; repeated initialization and incompatible/non-empty files fail closed. No migration or overwrite is permitted.
3. Adds non-negative, unique-per-parent integer `ordinal` columns and composite order keys for every represented IncidentRecord vector: evidence, plans, approvals, rule audits, attempts, prepared terminations, execution observations, verification batches, and accepted events. `plan_evidence` gets a per-plan ordinal. Nested `RuleAudit.evidenceRefs` and `VerificationBatch.evidence` use child tables with their own ordered ordinals. Every load must explicitly use `ORDER BY ordinal`; no relying on rowid, PK order, timestamps, or unspecified row order. Whether these normalized child relations retain all required JSON metadata is pending review.
4. Adds `typeof(column)='integer'` and signed bounds to integer fields so fractional REAL values (including values arriving through numeric coercion) are rejected. Version increments are permitted through `INT64_MAX` but rejected beyond it. Text IDs are checked as TEXT after SQLite affinity; this does not establish a generator or new-ID rule.
5. Keeps canonical metadata JSON columns where fields are not normalized. Codec validation remains required; SQL metadata/history is not execution authorization.
6. Retains candidate foreign keys, uniqueness, partial one-open-target index, termination guard, recordVersion-only termination trigger, history key, immutability guards, and no-delete protections.
7. No migration is implemented. Proposed policy: v1 may be installed only into a verified empty fresh database; a separate numbered migration requires independent approval, preconditions, atomic rollback behavior, backups/recovery and forward-version refusal. Booking and Incident stores remain separate.

### New-database initialization and connection rules — PROPOSED

- The caller must exclusively create a new temporary file (`open(..., 'xb')`) and prove ownership; SQL cannot distinguish an existing empty version-zero file from a newly created one. Before running the schema, require `PRAGMA user_version=0`, no non-internal schema objects/data, and `PRAGMA foreign_keys=ON` read back as 1. Never delete/replace an existing DB or WAL/SHM sidecars.
- The SQL first creates only TEMP preflight objects. A TEMP trigger checks `main.user_version=0` and no user schema objects before any persistent DDL; only then does it set the previously decided `journal_mode=WAL` and `synchronous=FULL` and start the schema transaction. Any failure must close the connection and leave the main database schema, rows and user_version unchanged. Unknown/incompatible schemas and repeated initialization fail closed.
- `foreign_keys=ON` per connection, `journal_mode=WAL`, and `synchronous=FULL` are **prior design decisions** and are set/verified in this isolated proposal. They are not pending policy choices. Exact busy timeout, lock/retry policy, schema migration protocol, retention, filesystem assumptions, power-loss guarantees and the operational meaning of “durable” remain **PENDING APPROVAL**.
- The versioned initializer is review-only. It does not recover, overwrite, migrate, or repair an existing database; schema errors must be reported, not converted to success-shaped fallback.

## SQL-only values: producers, validation, retry/reopen and unresolved policy

| Value | Available source / candidate mapping | Validation and retry/reopen requirements | Status / missing decision |
|---|---|---|---|
| `target_key` | SQL identity for the same immutable configured target/session lineage; no matching field in `SqliteConfiguration` (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:104-109`; candidate SQL `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:4,6-18,205-211`). | Generate once from an approved stable identity source, persist unchanged, and compare on reopen; do not infer from mutable evidence or database path. No deterministic producer or re-key procedure is in this assignment. | **BLOCKED / PENDING APPROVAL:** identity inputs, canonical encoding, digest/key format, rotation and compatibility. Never synthesize in repository.
| `audit_id` | `RuleAudit` fields are only rulesetVersion, matchedRuleId, evidenceRefs, evaluatedAt (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:481-486`); candidate SQL `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:110-115`. | Stable across retry, reopen and collection reorder; unique and tied to the same exact audit. Preserve array position with `ordinal`; identity cannot be derived from an unstable ordinal alone. | **PENDING APPROVAL:** no contract ID or approved allocator/collision policy.
| `verification_id` | `VerificationBatch` fields are attemptId, outcomes and evidence (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:565-571`); candidate SQL `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:101-109`. | Stable across retry/reopen and distinct for separately recorded batches; preserve `ordinal`; do not key by timestamp. | **PENDING APPROVAL:** no contract ID or allocator/retry identity.
| `checked_at_ms` | SQL candidate timestamp at `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:101-109`; no C++ source in `VerificationBatch` (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:565-571`). | If an owner approves a producer, encode exact signed UTC epoch milliseconds; retry must retain the original value. Never substitute wall clock, max evidence timestamp or attempt time. | **BLOCKED:** producer and temporal meaning absent.
| `accepted_events` | `acceptedEventIds` supplies event IDs only (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:580-588`); SQL asks for payload hash and acceptance time (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:116-120`). | Preserve event ID exactly; equality/retry must compare approved canonical payload hash; no `INSERT OR REPLACE`. | **PENDING APPROVAL:** payload source, canonical hash input/algorithm, accepted time and same-ID/different-payload behavior. Never hash the ID as a stand-in.
| `closed_at_ms` | SQL-only nullable epoch milliseconds (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:14-16`); no field in Incident or IncidentRecord (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:515-525,580-588`). | Reopen must verify consistency with an approved terminal transition; do not derive from latest evidence or current time. | **PENDING APPROVAL:** closure event/time source and consistency/reconciliation.
| `unresolved_effects` | SQL-only 0/1 guard (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:15-16`). | Validate exactly 0 or 1 and compare on reopen against an approved exhaustive effect calculation; never let a caller provide authority. | **PENDING APPROVAL:** exhaustive effect states and calculation.

**Retry/reopen general rule:** immutable IDs, ordinal, timestamps and payload digest must round-trip exactly; on duplicate request compare complete immutable content and return only the contract-approved idempotent result. Conflicting content is a conflict, not an overwrite. These are proposed repository rules until contract owners accept them.

## Ordering rules — proposed

For every collection table, repository reads must spell `ORDER BY ordinal ASC` and verify ordinals are unique, non-negative and contiguous if contiguity is approved. Unique/non-negative are encoded by this draft; **contiguity is not assumed**. For nested evidence references, order by `(parent_id, ordinal)`. Reopen tests use deliberately shuffled insertion order and distinct non-sorted labels, close all connections, reopen, and compare each reconstructed collection/reference sequence against the insertion fixture. The SQL smoke test exercises the order columns directly, not a C++ aggregate codec or repository.

## Integer conversion and bounds — proposed implementation obligation

SQLite `INTEGER` is signed 64-bit: `INT64_MIN=-9,223,372,036,854,775,808`, `INT64_MAX=9,223,372,036,854,775,807`. `Version` is `std::uint64_t` (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:23`). Mapping is checked only: before binding uint64, reject values above `INT64_MAX`, then cast to int64; on read reject negative/out-of-domain values before converting to uint64. Never silently narrow, wrap, clamp, saturate, or convert through double; do not change the C++ contract. Integer SQL fields use `typeof(...)= 'integer'`, with exact timestamps checked as signed UTC milliseconds and ordinals constrained to non-negative int64. Identifier fields are TEXT in the proposed schema, so no identifier integer bound is defined; numeric-looking identifier text must remain text. Python SQL tests exercise SQLite constraints, not C++ conversion code.

## Prepared termination transaction — reviewed behavior, implementation NOT RUN

The coordinator supplies `UtcTime now` to the repository operation; the repository must not create its own timestamp, add a Session argument, state, reason, or public C++ field. Under one `BEGIN IMMEDIATE`, validate incident ownership, open incident, Prepared attempt, absence of claim, expected record version, and one reason from `PlanCancelled`, `PlanInvalidated`, `PlanExpired`, `ControllerRestart`. Insert the termination at the supplied time, increment only `recordVersion` once, preserve status/incidentRevision/unresolved blockers, rehydrate the exact post-transition record, append immutable `record_history` for that exact version, and commit all together. Same-reason repeat returns the original durable receipt; another reason conflicts. No successful receipt unless COMMIT is confirmed. A failed/uncertain commit blocks action and requires durable reload/reconciliation; never blindly repeat a possibly applied action.

A trigger alone cannot guarantee that the matching immutable `record_history` snapshot is persisted. Prepared termination, the single `recordVersion` increment, and the exact snapshot for that committed version must be written under one `BEGIN IMMEDIATE` transaction; rollback on any pre-commit failure and return success only after confirmed COMMIT. The SQL trigger is only a row-level guard. The harness deliberately does **not** exercise the termination operation or claim to verify this transaction contract.

## claimDispatch, crash/restart and execution capacity — design only, NOT IMPLEMENTED

A future repository would take `BEGIN IMMEDIATE`, reload and validate the latest record and guards, insert the unique claim, apply the exact reviewed state transition, serialize the exact new record, append its immutable history snapshot in that same transaction, and commit. Only confirmed commit can produce a receipt to the coordinator. No claim may be sent to the external process before then. If the commit outcome is uncertain, do not report success or dispatch: reopen and reconcile claim, state and matching history in one consistent snapshot; if unreadable or inconsistent, block actions and do not replay.

On process restart, a committed claim means the attempt may have been invoked: do not automatically replay it. Reconcile durable claim/result/history under the reviewed policy; uncertain outcomes remain blocked. An unclaimed terminated Prepared attempt is never dispatchable; a termination does not itself synthesize an execution result.

A successful claim must also prove the complete authorized attempt result and the following full record-history snapshot can be stored, without deleting evidence or truncating history. Candidate strategies, all **PENDING APPROVAL** and not implemented:

1. **Bounded-result reservation:** establish reviewed per-field/result-byte maxima and a maximum record size, compute a conservative upper bound for complete result plus full next snapshot before claim, and persist a reservation tied to attempt/version inside the claim transaction. This needs a defined release/consume/recovery lifecycle and proof that the bound includes JSON escaping, metadata and concurrent writes.
2. **Durable preallocation:** reserve actual SQLite/database/filesystem pages (or a dedicated append-only result slot plus history budget) before claim, then consume the reservation when writing outcome/history. SQLite page allocation, WAL/journal growth, checkpoints, filesystem free-space races and power loss mean a byte counter alone is not proof; a tested platform/durability policy is required.
3. **Fail-closed precondition:** if neither strategy demonstrates durable storage for every authorized outcome, do not authorize dispatch. Never truncate/delete an earlier snapshot, discard an outcome, return fake success, or dispatch on uncertain commit.

No reservation table or claim integration is included as operational behavior in this review SQL. WAL, `synchronous=FULL`, and per-connection `foreign_keys=ON` are prior design decisions; exact busy timeout, migrations and durability proof still require reviewer decisions.

## Reproducible isolated validation

Only the standalone schema and Python validation script are run. The script creates temporary databases in a fresh temporary directory, including synthetic non-empty/versioned files for safe-refusal tests. It never connects to an application database and deletes only its own temporary directory after the run.

Run from `C:\dev\RS24IncidentSqliteV1Review`:

```powershell
py -3 --version
py -3 -c "import sqlite3; print(sqlite3.sqlite_version)"
py -3 RiviveShieldWorkspace\tests\validate_incident_schema_v1.py
```

Actual environment: Windows 11 x64 (`Windows-11-10.0.26300-SP0`), Python `3.14.10` (`64bit`), SQLite `3.50.4`. Actual result: **9 passed, 0 failed, 9 total**. Test matrix:

| ID | Test | Expected outcome | Status |
|---|---|---|---|
| S01 | Exclusive fresh temporary DB initialization; schema marker, `user_version`, per-connection FK, WAL, `synchronous=FULL` and `foreign_key_check` | PASS | PASS |
| S02 | Refuse empty `user_version=9`, non-empty sentinel, incompatible schema, and repeated initialization; schema, rows and `user_version` unchanged for each | PASS | PASS |
| S03 | Synthetic FK, partial unique active target, status/check constraints and delete/identity guards | PASS | PASS |
| S04 | Fractional numeric and text-coerced version/ordinal/timestamp rejection; signed timestamp and ordinal boundaries; numeric-looking ID remains TEXT | PASS | PASS |
| S05 | Duplicate and negative evidence/plan ordinals; duplicate `plan_evidence` ordinal with distinct evidence reference | PASS | PASS |
| S06 | Duplicate parent ordinals and nested `RuleAudit.evidenceRefs` / `VerificationBatch.evidence` ordinals | PASS | PASS |
| S07 | Reverse/shuffled insertion, close/reopen and deterministic `ORDER BY ordinal` for parent and nested collections | PASS | PASS |
| S08 | `INT64_MAX-1` termination version increment succeeds; overflow beyond `INT64_MAX` rejected without changing version, related rows or history | PASS | PASS |
| S09 | Immutable `record_history` update/delete rejection and version-key uniqueness | PASS | PASS |
| N01 | C++ uint64_t/int64 overflow bind/read guards | NOT RUN | C++ repository/conversion implementation absent |
| N02 | Prepared termination receipt, atomic history append, same-reason retry and reason conflict | NOT RUN | No Incident repository/transaction implementation |
| N03 | Injected history snapshot write failure rolls back and grants no dispatch authority | NOT RUN | No claim/termination integration |
| N04 | Uncertain COMMIT, durable reconciliation and no success-shaped receipt | NOT RUN | No repository or commit fault injection |
| N05 | Crash/restart after claim without replaying the external attempt | NOT RUN | No dispatch integration |
| N06 | Complete future attempt-result + full-history capacity reservation under disk-full/power-loss conditions | NOT RUN | Reservation and platform durability policy pending |
| N07 | Busy-timeout, migration, filesystem and power-loss policy certification | NOT RUN | Operational policies and environment remain pending; WAL/FULL/FK choices are prior decisions and S01 smoke-tests the configured pragmas |
| N08 | Claim/termination ordinal constraints in repository transaction context | NOT RUN | Would require executing the explicitly excluded dispatch/termination behavior |

These SQL smoke tests are not W26, application acceptance, concurrency certification, or proof of power-loss durability.
