# RS-24 — Pre-coding SQLite schema and durability review proposal

**Owner:** Ameen  | **Reviewer:** Shehab  | **Status:** PROPOSED / REVIEW REQUIRED — NOT APPROVED OR IMPLEMENTED

**Source:** `Rivive_Shield-main (1).zip` supplied for this review, not a pinned Git history checkout. Use adopted P3-R2 / commit `2f9267f` to confirm exact declarations before coding. The comments in bundled `p3_draft.hpp` and SQL files say candidate/draft; their labels alone do not override the separate review decisions.

## 1. Existing artifacts: reuse, do not silently adopt

- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/booking_proposed.sql`: `rooms`, `bookings`, `booking_intervals` and overlap-prevention trigger, with request ID as unique booking key. Explicitly states **fresh test DB only; no migration or runtime PRAGMA policy**.
- `.../schemas/incident_proposed.sql`: incident aggregate normalization, guard triggers, and immutable evidence/history, including `prepared_attempt_terminations`, claim and CAS protections. Explicitly states **review candidate, not an approved schema/migration**.
- `.../contracts/p3_draft.hpp` plus `docs/EXACT_CATALOG.md`: exact public methods for the two repositories; `SqliteConfiguration` has `databasePath`, `busyTimeout`, `openMode`. Do not add project classes, API signatures, hidden fields, or new relationships.
- `.../docs/BOOKING_HTTP_CONTRACT.md` and `docs/BEHAVIOR_AND_GATES.md` define booking and incident behavior. Schema triggers alone do not certify application logic.
- `.../checks/check_booking_schema.py` and `check_incident_schema.py` are limited smoke checks, **not** Windows x64 crash/concurrency/acceptance evidence.

## 2. Storage boundaries and serialization (review candidates)

| Store | Tables from existing proposal | Serialization and invariants |
|---|---|---|
| Booking SQLite file | `rooms`, `bookings` | Stable text identifiers, UTC integer milliseconds in SQLite; UI/wire UTC format is separate. Room FK; `starts_at_ms < ends_at_ms`; half-open intervals permit adjacency; same-room overlap rejected by trigger and serialized transaction; `request_id` uniquely associates request/persisted booking. `synthetic_label` must match exact decoded request on same-key retry. |
| Incident SQLite file | `incidents`, `evidence`, `plans`, `plan_evidence`, `approvals`, `attempts`, `dispatch_claims`, `prepared_attempt_terminations`, `execution_observations`, `verification_batches`, `rule_audits`, `accepted_events`, `record_history` | UTC integer milliseconds; metadata-only canonical JSON and bounded lengths; immutable historical rows and canonical record snapshot; explicit foreign keys/unique IDs; `record_version` and `incident_revision` CAS; one open incident per configured target; uncertain/claimed work cannot be silently erased, replayed, or closed. |

Propose **two distinct canonical database paths** and reject aliases pointing to the same underlying file. Treat SQLite integer time/ID conversion, canonical JSON, enum encoding, overflow bounds and corrupted input as reviewed codec policy; this file does **not** approve a new C++ API or codec class. No raw HTTP payload/body persistence. No cross-file atomicity claims.

## 3. SQLite configuration for Shehab/Usama to decide BEFORE implementation

**Proposal only (values not yet approved):**
- `PRAGMA foreign_keys=ON` on **every** connection; confirm it reads back as 1, before any transaction.
- `PRAGMA journal_mode=WAL` **proposal** on locally owned, writable files; verify returned journal mode. If unsupported, fail setup instead of silently downgrading. Preserve `-wal` / `-shm` files, never manually delete them.
- `PRAGMA synchronous=FULL` **proposal** for durability-sensitive incident/booking commits; confirm value on each open. This cannot prove universal power-loss durability.
- `busy_timeout=2000 ms` **proposed default**; respect reviewed `SqliteConfiguration.busyTimeout`, reject negative/unbounded values and use bounded handling. Do not spin/retry uncertain commit or OS actions.
- `BEGIN IMMEDIATE` **proposed** for booking create/overlap/idempotency, incident aggregate save/CAS, claimDispatch and terminatePreparedAttempt. Use `COMMIT` success as sole criterion to return successful receipt or dispatch authority. On precommit failure explicitly rollback if active; on ambiguous COMMIT do not report success or dispatch/replay.
- **OpenExisting:** fails when missing or invalid, never CREATE. **InitializeNew:** explicit first setup only, fails if file exists; never overwrite corrupted DB. Prevent booking path = incident path, including path aliases.
- No accepted page-cache size, checkpoint scheduling, backup method, SQLite amalgamation version, portability of WAL on network FS, or numeric retry count is established by these candidates. Record them as decisions rather than pretending they are fixed.

## 4. Migration/version and retention policy: proposed review gates

- Proposed `PRAGMA user_version = 1` on newly initialized databases, written atomically together with creation of the reviewed v1 schema. Determine current `user_version` and compatible schema before normal operations.
- **No automatic migration for unknown legacy DBs** until independently reviewed version-to-version scripts, backup/restore and crash tests exist. Unknown/newer/corrupt version -> fail closed and preserve the file; no silent recreation.
- Proposed migration workflow when approved: copy/test fixture in isolated temp path; exclusive maintenance window; verify no concurrent writers; transactionally apply reviewed migration; validate `foreign_key_check`, `integrity_check` and compatibility; commit before reopening. Backup/rollback and `user_version` consistency must be tested. Migrations may need WAL checkpoint policy review.
- Proposed retention: **no automatic deletion/purging in this milestone** for incident/event/attempt/audit and booking rows; preserves evidence and idempotency. Any later cleanup/export/retention window needs explicit reviewed policy. Distinguish immutable business evidence from storage-lifetime policy and privacy requirements; protect local files and logs.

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

Record Windows x64 compiler/OS/SQLite build+digest, exact test sources, commands, logs, result and revision. Separately repeat supported macOS checks on actual Mac later; do not mark historic feasibility as native integrated acceptance. Power-loss durability is NOT proven by controlled process-kill tests.

## 7. Explicit questions for reviewer decision

1. Are the **existing proposed SQL schemas** accepted as v1 design input, or what exact reviewed SQL change is required? (The incident SQL has storage-only metadata such as `target_key`; ensure canonical mapping without adding unapproved C++ fields.)
2. Approve/modify proposed `WAL`, `FULL`, `2000ms`, `BEGIN IMMEDIATE`, FK verification, and file-open rules on both Windows/macOS; determine fixed SQLite source version and WAL checkpoint policy.
3. Approve/modify v1 `user_version`, fail-closed strategy for unsupported migrations, and no-auto-purge retention for the milestone.
4. Confirm serialization/canonical JSON, schema history/version CAS and fail-closed behavior for uncertain claims; clarify any unresolved cleanup/state-transition policy prior to code.
5. Confirm Windows x64 fixture matrix, acceptance evidence and independent reviewer path. **No schema, C++ implementation, acceptance, or platform tests are claimed here.**

**Decision requested:** Reviewer comments / approved configuration & schemas / explicit changes. Until then RS-24 remains IN PROGRESS; keep checklist unmarked.
