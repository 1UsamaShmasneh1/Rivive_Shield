# RS-24 — Pre-coding SQLite schema and durability review proposal

**Owner:** Ameen  | **Reviewer:** Shehab  | **Status:** PRE-CODING REVIEW PASSED WITH CLARIFICATIONS — NOT IMPLEMENTED OR ACCEPTED

**Sources:** [Original proposal and matrix](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/3766519e7d27b9bc109a2e58b96d5fdfba52e5dd); adopted P3-R2 declarations at `2f9267f`; [independent pre-coding decision](https://trello.com/c/vxp2NJIv#action-6b16c9c6b0af3c4b1288cde9). This is a design decision record; it does not change the SQL or C++ sources.

## 1. Existing artifacts: reuse, do not silently adopt

- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/booking_proposed.sql`: two v1 tables, `rooms` and `bookings`; `booking_intervals` is a non-unique index on `bookings(room_id, starts_at_ms, ends_at_ms)`, not a third table. The overlap-prevention trigger remains in the proposal, with request ID as unique booking key. Explicitly states **fresh test DB only; no migration or runtime PRAGMA policy**.
- `.../schemas/incident_proposed.sql`: incident aggregate normalization, guard triggers, and immutable evidence/history, including `prepared_attempt_terminations`, claim and CAS protections. Explicitly states **review candidate, not an approved schema/migration**.
- `.../contracts/p3_draft.hpp` plus `docs/EXACT_CATALOG.md`: exact public methods for the two repositories; `SqliteConfiguration` has `databasePath`, `busyTimeout`, `openMode`. Do not add project classes, API signatures, hidden fields, or new relationships.
- `.../docs/BOOKING_HTTP_CONTRACT.md` and `docs/BEHAVIOR_AND_GATES.md` define booking and incident behavior. Schema triggers alone do not certify application logic.
- `.../checks/check_booking_schema.py` and `check_incident_schema.py` are limited smoke checks, **not** Windows x64 crash/concurrency/acceptance evidence.

## 2. Storage boundaries and serialization (v1 design baseline)

| Store | Tables from existing proposal | Serialization and invariants |
|---|---|---|
| Booking SQLite file | `rooms`, `bookings` | Stable text identifiers, UTC integer milliseconds in SQLite; UI/wire UTC format is separate. Room FK; `starts_at_ms < ends_at_ms`; half-open intervals permit adjacency; same-room overlap rejected by trigger and serialized transaction; `request_id` uniquely associates request/persisted booking. `synthetic_label` must match exact decoded request on same-key retry. |
| Incident SQLite file | `incidents`, `evidence`, `plans`, `plan_evidence`, `approvals`, `attempts`, `dispatch_claims`, `prepared_attempt_terminations`, `execution_observations`, `verification_batches`, `rule_audits`, `accepted_events`, `record_history` | UTC integer milliseconds; metadata-only canonical JSON and bounded lengths; immutable historical rows and canonical record snapshot; explicit foreign keys/unique IDs; `record_version` and `incident_revision` CAS; one open incident per configured target; uncertain/claimed work cannot be silently erased, replayed, or closed. |

Propose **two distinct canonical database paths** and reject aliases pointing to the same underlying file. Treat SQLite integer time/ID conversion, canonical JSON, enum encoding, overflow bounds and corrupted input as reviewed codec policy; this file does **not** approve a new C++ API or codec class. No raw HTTP payload/body persistence. No cross-file atomicity claims.

## 3. Reviewed SQLite configuration

**Pre-coding design decisions; runtime readback is still required:**
- `PRAGMA foreign_keys=ON` on **every** connection; confirm it reads back as 1, before any transaction.
- `PRAGMA journal_mode=WAL` on locally owned, writable files; verify returned journal mode. If unsupported, fail setup instead of silently downgrading. Preserve `-wal` / `-shm` files, never manually delete them.
- `PRAGMA synchronous=FULL` for durability-sensitive incident/booking commits; confirm value on each open. This cannot prove universal power-loss durability.
- `busy_timeout=2000 ms` **default where applicable**; respect reviewed `SqliteConfiguration.busyTimeout`, reject negative/unbounded values and use bounded handling. Do not spin/retry uncertain commit or OS actions.
- `BEGIN IMMEDIATE` for booking create/overlap/idempotency, incident aggregate save/CAS, claimDispatch and terminatePreparedAttempt. Use `COMMIT` success as sole criterion to return successful receipt or dispatch authority. On precommit failure explicitly rollback if active; on ambiguous COMMIT do not report success or dispatch/replay.
- **OpenExisting:** fails when missing or invalid, never CREATE. **InitializeNew:** explicit first setup only, fails if file exists; never overwrite corrupted DB. Prevent booking path = incident path, including path aliases.
- Page-cache size, checkpoint scheduling, backup method, network filesystem support, and any numeric retry limit are not established. The checked upstream source pin is below; it is not a record of what the project currently links.

## 4. Reviewed migration, version, and retention policy

- Use `PRAGMA user_version = 1` on newly initialized databases, written atomically together with creation of the reviewed v1 schema. Determine current `user_version` and compatible schema before normal operations.
- **No automatic migration for unknown legacy DBs** until independently reviewed version-to-version scripts, backup/restore and crash tests exist. Unknown/newer/corrupt version -> fail closed and preserve the file; no silent recreation.
- Proposed migration workflow when approved: copy/test fixture in isolated temp path; exclusive maintenance window; verify no concurrent writers; transactionally apply reviewed migration; validate `foreign_key_check`, `integrity_check` and compatibility; commit before reopening. Backup/rollback and `user_version` consistency must be tested. Migrations may need WAL checkpoint policy review.
- Retention: **no automatic deletion/purging in this milestone** for incident/event/attempt/audit and booking rows; preserves evidence and idempotency. Any later cleanup/export/retention window needs explicit reviewed policy. Distinguish immutable business evidence from storage-lifetime policy and privacy requirements; protect local files and logs.

## 5. Required transaction algorithms (semantic design, not implementation)

**Booking createIfAvailable:** validate request; `BEGIN IMMEDIATE`; read by `request_id`; identical exact canonical payload -> return prior persisted booking after safe transaction completion (created=false); differing payload -> Conflict, no write; else check room existence and half-open overlap under same write lock; insert booking/idempotency outcome in same file transaction; `COMMIT` confirmed -> created=true and response; any error -> rollback/uncertain outcome (never blind automatic retry). Expose only GET rooms/bookings and POST bookings; no cancel/update route. See separate reviewed wire contract.

**Incident save:** `BEGIN IMMEDIATE`; expected-version CAS, aggregate validation, FK/immutability and canonical mapping, append history in same transaction; return SaveReceipt only after committed durable readback conditions reviewed. Preserve NeedsReview/uncertain blockers and prevent version overflow.

**claimDispatch:** `BEGIN IMMEDIATE`; validate exact owned target, plan, approval, process identity, expected version, expiry and still-unclaimed/un-terminated Prepared attempt; append unique claim, transition once to Dispatching/Executing, persist record/history atomically; only on successful COMMIT may coordinator consider one authorized invocation. Uncertain COMMIT -> no invocation; reread and reconcile, **never replay**.

**terminatePreparedAttempt:** guard against already claimed, expired/invalid session and changed version; append termination with reason in same transaction as version/history; no deletion or implicit incident closure.

## 6. Windows x64 verification matrix (PLANNED, NOT EXECUTED)

| Area | Test fixtures / expected gate |
|---|---|
| Creation/reopen | fresh booking/incident files; stable contents and revisions after process restart; missing/invalid/corrupt OpenExisting fails without replacement |
| Booking semantics | same request ID same payload returns prior result; same ID altered payload rejected; same-room overlapping times rejected; adjacency allowed; distinct rooms valid; UTC boundary/order validation |
| Concurrency | parallel same-id, different-id overlap, SQLite_BUSY/LOCKED, competing CAS; exactly one valid winner and bounded wait |
| Transaction rollback | failing FK/trigger after earlier statements; explicit rollback leaves no partial booking/incident/receipt |
| Controlled crash | kill test process immediately before/after confirmed COMMIT; distinguish lost reply from uncommitted state; preserve prior committed booking and incident records |
| Incident authority | stale/version overflow, one active target, duplicate claim, termination versus claim race; no second dispatch on uncertain claim |
| Corrupt/untrusted input | truncated DB, malformed canonical JSON, invalid IDs, missing sidecars/permissions, mismatched schema/user_version; fail closed, preserve evidence |
| Receipt readback | re-open to verify SaveReceipt record version/history, persisted claim and termination; fail on missing/mismatched history |
| Migration/retention | version mismatch fails closed until separate migration accepted; no unapproved purge |

Record Windows x64 compiler/OS/SQLite build+digest, exact test sources, commands, logs, result and revision. Current acceptance scope: Windows x64 cases W01–W24 and W26. Keep macOS ARM64 W25 in the matrix as `NOT RUN — OUTSIDE CURRENT WINDOWS X64 SCOPE`; no Mac pass is inferred or required for the Windows-only acceptance. Power-loss durability is NOT proven by controlled process-kill tests.

## 7. Verified upstream SQLite source pin

Use the official **SQLite 3.54.1** amalgamation for this RS-24 baseline. References: [SQLite release log](https://www.sqlite.org/releaselog/3_54_1.html) and [official upstream ZIP](https://sqlite.org/2026/sqlite-amalgamation-3540100.zip).

| Artifact | SHA3-256 |
|---|---|
| `sqlite-amalgamation-3540100.zip` | `92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30` |
| `sqlite3.c` | `e2b869d3003b33c942b7dd7063604fbc53553e1b66609570df39b9b7b558ee81` |
| `sqlite3.h` | `15ef3f5dbc4a7a980f828fa0d1e473cee5a124e7bb77e9bc70fc0bfa3f9a2af8` |

`SQLITE_SOURCE_ID`: `2026-10-16 14:45:20 555e07ef33f69a0957d24d8e555b702464a131d6f1607f4c3c1e4551e8e6ca76`.

The ZIP and both extracted entries were hashed without executing them; the ZIP and `sqlite3.c` match upstream's published checksums. The header digest above was measured from that verified ZIP. No source file was added, no build was relinked, and no Windows or Mac test was run by this documentation change. Before acceptance, wire the exact files into the build, verify the linked version/source ID, then record the actual Windows x64 results. Keep all runtime acceptance items open.
