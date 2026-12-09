# RS-24 Incident SQLite v1 review and isolated test matrix

**Status: review artifact only; schema and mappings are NOT APPROVED.** No Incident repository, production database initialization, dispatch authorization, or W26 validation is implemented by this assignment. Tests use only newly created temporary SQLite files and synthetic rows. Executed on Windows 11 x64 with Python `3.14.10` (`64bit`) and SQLite `3.50.4`; result: **7 PASS, 0 FAIL, 7 total**.

## Provenance and contract comparison

- Baseline branch commit: `eab1a61db5bb7c5e9765b29e60498509e98f306a`; the preceding SQL mapping is `RiviveShieldWorkspace/docs/RS24_INCIDENT_SQL_MAPPING.md` lines 1-76 and Codec proposal is `RiviveShieldWorkspace/docs/RS24_INCIDENT_CODEC_PROPOSAL.md` lines 1-249. Both label Incident SQL choices/proposals unapproved. The mapping explicitly records unresolved SQL-only values, vector ordering, and capacity reservation (mapping lines 14-38, 64-76).
- Requested P3-R2 design revision: `2f9267f23a058f3a6f6cdd29d240e6adf65129da`, merge subject “docs: adopt the reviewed RS-06 P3 contracts.” Its Git tree contains only `BookingBackend/`, root CMake files, `RiviveShield/`, and `vcpkg.json`; it contains no P3 contract, Incident SQL, catalog, or termination-mapping paths. Consequently, this revision cannot supply the requested field-level source files for a direct SQL comparison. Do not treat the later draft sources as though they were present in that commit.
- Available reviewed-source snapshot: `64de5872cf3b97319e60c0d2f0c08e20ac8f2990`. Its `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:2-3` says “review candidate” and “not the frozen P3-R2 contract”; `schemas/incident_proposed.sql:1` says candidate only and not an approved schema/migration. `docs/TERMINATION_REPOSITORY_MAPPING.md:1-3` likewise describes a candidate delta from frozen revision `406ab2d74e72aa53fe066222dc06d407c6e09980`. These are useful review evidence, not proof of approval.
- Contract-backed declarations in the available header: `Version=std::uint64_t` and `UtcTime` are at `p3_draft.hpp:23-24`; `SqliteConfiguration` has database path, busy timeout, and open mode only (`:104-109`); `RuleAudit` lacks an ID (`:481-486`); Incident vectors are at `:515-525`; attempt claim time is optional (`:536-545`); `VerificationBatch` has no check time or ID (`:565-571`); termination has attempt, time and a plain string reason (`:574-578`); `IncidentRecord` has exactly its seven declared fields (`:580-588`). Absence of corresponding fields is a source gap, not permission to invent one.
- Existing candidate SQL layout and obligations are at `incident_proposed.sql:4-128,205-236`. It includes `target_key`, `closed_at_ms`, `unresolved_effects`, `verification_id`, `audit_id`, `checked_at_ms`, and accepted-event hash/time without C++ sources; it has no ordinal columns, and says migrations/durability policy are unestablished. Compare this review SQL against that candidate only; every extra v1 choice below is proposed.
- Prepared termination review requirements in the available mapping are `TERMINATION_REPOSITORY_MAPPING.md:5-9,11-14`: ownership/open/Prepared/no-claim/version guards; four reasons; recordVersion-only increment; same-transaction immutable history; no receipt on uncertain commit; no replay after restart. The mapping itself is a review candidate, and the specified P3-R2 source commit does not include it.

## Proposed schema v1 — NOT APPROVED

`RS24_INCIDENT_SCHEMA_V1_REVIEW.sql` is a review-only fresh-database schema. Its differences from candidate `incident_proposed.sql` are:

1. Adds an `incident_schema_version` row and SQLite `user_version=1`; neither a version marker nor migration protocol is approved by the source (`incident_proposed.sql:235-236`).
2. Wraps creation in `BEGIN IMMEDIATE` and has a transactional guard that aborts if the database contains any existing user table/view/trigger. The caller must independently verify emptiness, turn foreign keys on before the transaction, verify they are enabled, execute against a brand-new temporary/new file, and never retry over an existing store. DDL failure rolls back; unknown/newer versions and any non-empty file fail closed. No existing database is opened or changed by the validation script.
3. Adds non-negative, unique-per-parent `ordinal` columns and composite order keys for every represented IncidentRecord vector: evidence, plans, approvals, rule audits, attempts, prepared terminations, execution observations, verification batches, and accepted events. `plan_evidence` gets a per-plan ordinal. Nested `RuleAudit.evidenceRefs` and `VerificationBatch.evidence` are represented by child tables with their own ordinals. All loads must use explicit `ORDER BY ordinal` at every level; no reliance on rowid, PK order, timestamp order, or unspecified SQLite row order. Whether these child relations preserve the desired JSON metadata atomically is pending review.
4. Keeps canonical metadata JSON columns for fields not projected by the candidate normalized schema. The isolated codec must validate exact UTF-8/JSON representation; SQL does not coerce it or make snapshots authorization.
5. Retains the candidate's foreign keys, uniqueness, partial one-open-target index, termination guard, recordVersion-only termination trigger, history key, immutability guards, and no-delete protections, while adding `ordinal` uniqueness and an int64 overflow guard for recordVersion increments.
6. No migration is implemented. Proposed policy: v1 may be installed only into a verified empty fresh database; a separate numbered migration requires independent approval, preconditions, atomic rollback behavior, backups/recovery and forward-version refusal. Booking and Incident stores remain separate.

### New-database initialization and connection rules — PROPOSED

- Create a new temporary file with exclusive file creation at the caller; verify the file was newly created and empty, with no user objects and `PRAGMA user_version=0`. Never delete/replace an existing DB or its WAL/SHM sidecars.
- Open it; execute `PRAGMA foreign_keys=ON` before any transaction; query it back and require `1`. Then execute the review SQL transaction. Verify exactly one schema marker with version 1, `PRAGMA user_version=1`, and a clean `PRAGMA foreign_key_check` before accepting initialization.
- Any SQL, validation, or commit error: rollback if possible, report failure, and preserve the file if ownership is uncertain. No success-shaped fallback. The SQL guard independently refuses existing user objects; the harness test checks this on another newly created temporary DB seeded with a synthetic sentinel.
- WAL vs rollback journal, `synchronous`, busy timeout, lock/retry policy, schema upgrade policy, retention, filesystem assumptions, power-loss durability, and what “durably stored” means remain **PENDING APPROVAL**. Do not choose defaults from this proposal.

## SQL-only values: producers, validation, retry/reopen and unresolved policy

| Value | Available source / candidate mapping | Validation and retry/reopen requirements | Status / missing decision |
|---|---|---|---|
| `target_key` | SQL identity for the same immutable configured target/session lineage; no matching field in `SqliteConfiguration` (`p3_draft.hpp:104-109`; candidate SQL `:4,6-18,205-211`). | Generate once from an approved stable identity source, persist unchanged, and compare on reopen; do not infer from mutable evidence or database path. No deterministic producer or re-key procedure is in this assignment. | **BLOCKED / PENDING APPROVAL:** identity inputs, canonical encoding, digest/key format, rotation and compatibility. Never synthesize in repository.
| `audit_id` | `RuleAudit` fields are only rulesetVersion, matchedRuleId, evidenceRefs, evaluatedAt (`p3_draft.hpp:481-486`); candidate SQL `:110-115`. | Stable across retry, reopen and collection reorder; unique and tied to the same exact audit. Preserve array position with `ordinal`; identity cannot be derived from an unstable ordinal alone. | **PENDING APPROVAL:** no contract ID or approved allocator/collision policy.
| `verification_id` | `VerificationBatch` fields are attemptId, outcomes and evidence (`p3_draft.hpp:565-571`); candidate SQL `:101-109`. | Stable across retry/reopen and distinct for separately recorded batches; preserve `ordinal`; do not key by timestamp. | **PENDING APPROVAL:** no contract ID or allocator/retry identity.
| `checked_at_ms` | SQL candidate timestamp at `incident_proposed.sql:101-109`; no C++ source in `VerificationBatch` (`p3_draft.hpp:565-571`). | If an owner approves a producer, encode exact signed UTC epoch milliseconds; retry must retain the original value. Never substitute wall clock, max evidence timestamp or attempt time. | **BLOCKED:** producer and temporal meaning absent.
| `accepted_events` | `acceptedEventIds` supplies event IDs only (`p3_draft.hpp:580-588`); SQL asks for payload hash and acceptance time (`incident_proposed.sql:116-120`). | Preserve event ID exactly; equality/retry must compare approved canonical payload hash; no `INSERT OR REPLACE`. | **PENDING APPROVAL:** payload source, canonical hash input/algorithm, accepted time and same-ID/different-payload behavior. Never hash the ID as a stand-in.
| `closed_at_ms` | SQL-only nullable epoch milliseconds (`incident_proposed.sql:14-16`); no field in Incident or IncidentRecord (`p3_draft.hpp:515-525,580-588`). | Reopen must verify consistency with an approved terminal transition; do not derive from latest evidence or current time. | **PENDING APPROVAL:** closure event/time source and consistency/reconciliation.
| `unresolved_effects` | SQL-only 0/1 guard (`incident_proposed.sql:15-16`). | Validate exactly 0 or 1 and compare on reopen against an approved exhaustive effect calculation; never let a caller provide authority. | **PENDING APPROVAL:** exhaustive effect states and calculation.

**Retry/reopen general rule:** immutable IDs, ordinal, timestamps and payload digest must round-trip exactly; on duplicate request compare complete immutable content and return only the contract-approved idempotent result. Conflicting content is a conflict, not an overwrite. These are proposed repository rules until contract owners accept them.

## Ordering rules — proposed

For every collection table, repository reads must spell `ORDER BY ordinal ASC` and verify ordinals are unique, non-negative and contiguous if contiguity is approved. Unique/non-negative are encoded by this draft; **contiguity is not assumed**. For nested evidence references, order by `(parent_id, ordinal)`. Reopen tests use deliberately shuffled insertion order and distinct non-sorted labels, close all connections, reopen, and compare each reconstructed collection/reference sequence against the insertion fixture. The SQL smoke test exercises the order columns directly, not a C++ aggregate codec or repository.

## Integer conversion and bounds — proposed implementation obligation

SQLite `INTEGER` is signed 64-bit: `INT64_MIN=-9,223,372,036,854,775,808`, `INT64_MAX=9,223,372,036,854,775,807`. `Version` is `std::uint64_t` (`p3_draft.hpp:23`). Before every uint64-to-SQL conversion, reject values above `INT64_MAX` before casting/binding; after reads, reject negative or otherwise invalid values before converting to uint64. Timestamp inputs use integral UTC milliseconds, checked against both source duration representation and signed SQLite limits. Ordinals must be `0..INT64_MAX`. Never use double, wrap, clamp, saturate, or treat SQLite overflow coercion as a valid integer. This assignment's Python smoke tests do **not** execute or prove C++ conversion guards.

## Prepared termination transaction — reviewed behavior, implementation NOT RUN

The coordinator supplies `UtcTime now` to the repository operation; the repository must not create its own timestamp, add a Session argument, state, reason, or public C++ field. Under one `BEGIN IMMEDIATE`, validate incident ownership, open incident, Prepared attempt, absence of claim, expected record version, and one reason from `PlanCancelled`, `PlanInvalidated`, `PlanExpired`, `ControllerRestart`. Insert the termination at the supplied time, increment only `recordVersion` once, preserve status/incidentRevision/unresolved blockers, rehydrate the exact post-transition record, append immutable `record_history` for that exact version, and commit all together. Same-reason repeat returns the original durable receipt; another reason conflicts. No successful receipt unless COMMIT is confirmed. A failed/uncertain commit blocks action and requires durable reload/reconciliation; never blindly repeat a possibly applied action.

The SQL trigger is a candidate guard only. The harness deliberately does **not** execute a termination insert or claim it verifies the transaction contract.

## claimDispatch, crash/restart and execution capacity — design only, NOT IMPLEMENTED

A future repository would take `BEGIN IMMEDIATE`, reload and validate the latest record and guards, insert the unique claim, apply the exact reviewed state transition, serialize the exact new record, append its immutable history snapshot in that same transaction, and commit. Only confirmed commit can produce a receipt to the coordinator. No claim may be sent to the external process before then. If the commit outcome is uncertain, do not report success or dispatch: reopen and reconcile claim, state and matching history in one consistent snapshot; if unreadable or inconsistent, block actions and do not replay.

On process restart, a committed claim means the attempt may have been invoked: do not automatically replay it. Reconcile durable claim/result/history under the reviewed policy; uncertain outcomes remain blocked. An unclaimed terminated Prepared attempt is never dispatchable; a termination does not itself synthesize an execution result.

A successful claim must also prove the complete authorized attempt result and the following full record-history snapshot can be stored, without deleting evidence or truncating history. Candidate strategies, all **PENDING APPROVAL** and not implemented:

1. **Bounded-result reservation:** establish reviewed per-field/result-byte maxima and a maximum record size, compute a conservative upper bound for complete result plus full next snapshot before claim, and persist a reservation tied to attempt/version inside the claim transaction. This needs a defined release/consume/recovery lifecycle and proof that the bound includes JSON escaping, metadata and concurrent writes.
2. **Durable preallocation:** reserve actual SQLite/database/filesystem pages (or a dedicated append-only result slot plus history budget) before claim, then consume the reservation when writing outcome/history. SQLite page allocation, WAL/journal growth, checkpoints, filesystem free-space races and power loss mean a byte counter alone is not proof; a tested platform/durability policy is required.
3. **Fail-closed precondition:** if neither strategy demonstrates durable storage for every authorized outcome, do not authorize dispatch. Never truncate/delete an earlier snapshot, discard an outcome, return fake success, or dispatch on uncertain commit.

No reservation table or claim integration is included as operational behavior in this review SQL. WAL, `synchronous`, busy timeout, migrations and durability proof require explicit reviewer decisions.

## Reproducible isolated validation

Only the standalone schema and Python validation script are run. The script creates temporary databases in a fresh temporary directory, including synthetic non-empty/versioned files for safe-refusal tests. It never connects to an application database and deletes only its own temporary directory after the run.

Run from `C:\dev\RS24IncidentSqliteV1Review`:

```powershell
py -3 --version
py -3 -c "import sqlite3; print(sqlite3.sqlite_version)"
py -3 RiviveShieldWorkspace\tests\validate_incident_schema_v1.py
```

Actual environment: Windows 11 x64 (`Windows-11-10.0.26300-SP0`), Python `3.14.10` (`64bit`), SQLite `3.50.4`. Actual result: **7 passed, 0 failed, 7 total**. Test matrix:

| ID | Test | Expected outcome | Status |
|---|---|---|---|
| S01 | Fresh empty temporary DB initialization, schema marker, user_version, FK pragma and `foreign_key_check` | PASS | PASS |
| S02 | Refuse a temporary DB with a synthetic sentinel and a version-only DB with unknown `user_version`; preserve both without creating Incident tables | PASS | PASS |
| S03 | Synthetic FK, partial unique active target, status/check constraints and delete/identity guards | PASS | PASS |
| S04 | Duplicate and negative evidence/plan ordinals; duplicate plan_evidence ordinal with distinct evidence reference | PASS | PASS |
| S05 | Duplicate parent ordinals and nested RuleAudit.evidenceRefs / VerificationBatch.evidence ordinals | PASS | PASS |
| S06 | Reverse/shuffled insertion, close/reopen and deterministic `ORDER BY ordinal` for parent and nested collections | PASS | PASS |
| S07 | Immutable record_history update/delete rejection and version-key uniqueness | PASS | PASS |
| N01 | C++ uint64_t/int64 overflow bind/read guards | NOT RUN | C++ repository/conversion implementation absent |
| N02 | Prepared termination receipt, atomic history append, same-reason retry and reason conflict | NOT RUN | No Incident repository/transaction implementation |
| N03 | Injected history snapshot write failure rolls back and grants no dispatch authority | NOT RUN | No claim/termination integration |
| N04 | Uncertain COMMIT, durable reconciliation and no success-shaped receipt | NOT RUN | No repository or commit fault injection |
| N05 | Crash/restart after claim without replaying the external attempt | NOT RUN | No dispatch integration |
| N06 | Complete future attempt-result + full-history capacity reservation under disk-full/power-loss conditions | NOT RUN | Reservation and platform durability policy pending |
| N07 | WAL/synchronous/busy-timeout, migration and power-loss policy | NOT RUN | Decisions pending; no operational environment configured |
| N08 | Claim/termination ordinal constraints in repository transaction context | NOT RUN | Would require executing the explicitly excluded dispatch/termination behavior |

These SQL smoke tests are not W26, application acceptance, concurrency certification, or proof of power-loss durability.
