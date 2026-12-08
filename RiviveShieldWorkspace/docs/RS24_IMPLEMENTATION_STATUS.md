# RS-24 implementation status

## Implemented in this branch

- The Booking repository follows the declared `SqliteBookingRepository` API and the booking contract: explicit initialize/open-existing modes, atomic idempotent creation, exact same-ID payload comparison, half-open overlap checks, room foreign keys, persisted UTC milliseconds, and sanitized `Result` errors. `InitializeNew` exclusively reserves the database, WAL, and SHM paths before SQLite opens them and retains those reservations through schema initialization; on failure it preserves the files rather than attempting path-based cleanup.
- The booking v1 schema is embedded at configure time from the tracked `booking_proposed.sql`; the schema is not duplicated as hand-maintained C++ SQL.
- SQLite 3.54.1 is built once from the checksum-verified upstream amalgamation as a project-owned static C target. The C++ product language remains C++17; extension loading is disabled and thread safety enabled. BookingBackend checks the linked version and source ID at runtime.
- The Windows CTest harness uses only uniquely created synthetic temporary fixtures. It covers repository creation/reopen, exclusive `InitializeNew` behavior for existing database/sidecar paths, failed and concurrent initialization, absent/corrupt/wrong-schema inputs, idempotency, conflicts, overlap/adjacency, Unicode scalar bounds, real child-process contention, bounded busy handling, injected rollback/uncertain-receipt paths, and controlled crashes of its own child process before/after commit.

## Windows x64 developer verification

Run from the workspace directory in a Visual Studio 2026 x64 Developer PowerShell with the current `team-x64-debug` user preset:

```powershell
cmake --preset team-x64-debug -B out/build/rs24-x64-debug
cmake --build out/build/rs24-x64-debug --config Debug --parallel 8
ctest --test-dir out/build/rs24-x64-debug -C Debug --output-on-failure
& .\out\build\rs24-x64-debug\BookingBackend\BookingBackend.exe
```

Observed here: CMake 4.3.1-msvc1, Ninja 1.13.2, MSVC 19.52.37029 (x64), all targets built, and **16/16 CTest cases passed** after adding InitializeNew ownership regressions. BookingBackend printed SQLite 3.54.1 and the pinned source ID. `dumpbin /DEPENDENTS` found no SQLite DLL in BookingBackend or the test executable; the verbose x64 link command names exactly one SQLite provider, `third_party\sqlite\rivive_sqlite.lib`. The pinned C/H SHA3-256 values were rechecked after building.

| Acceptance IDs | Runnable cases / state |
|---|---|
| W01-W04 | `RS24_booking_creation_reopen`, `RS24_booking_initialize_new_existing_files`, `RS24_booking_initialize_new_failure`, `RS24_booking_initialize_new_concurrent`, `RS24_booking_open_modes_and_corruption`, `RS24_booking_schema_compatibility` — PASS |
| W05-W08 | `RS24_booking_idempotency_and_conflict`, `RS24_booking_overlap_adjacency_and_rooms`, `RS24_booking_two_processes` — PASS |
| W09-W13 | `RS24_booking_busy_timeout`, `RS24_booking_explicit_rollback`, `RS24_booking_crash_before_commit`, `RS24_booking_crash_after_commit`, `RS24_booking_uncertain_receipt` — PASS |
| W14-W24 | Incident repository cases — **BLOCKED** by the unresolved contract issues below |
| W25 | macOS ARM64 — **NOT RUN**, outside this Windows scope |
| W26 | Booking/Incident alias detection — **BLOCKED** until both store configurations can be checked before either store is opened |

These are developer tests, not Usama's independent acceptance. Crash cases terminate only their own controlled test child; they do not prove power-loss durability.

## Blocked: Incident Repository

No Incident repository implementation or success-shaped placeholder is included. The following required behavior is not established by the reviewed material:

1. The source schema itself says it is not approved: `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql:1` calls it a review candidate, not an approved schema or migration. The RS-24 pre-coding review likewise describes it as a candidate and not an implementation approval (`RS24_PRECODING_REVIEW_EN.md` at reviewed revision `61de4f7be0229688820acca07d115caafc26d73f`, section 1).
2. The public API declares `SqliteIncidentRepository` and the six repository operations at `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:639-667`, but the schema explicitly leaves target-key/configuration canonicalization, identifier allocation, JSON limits, and codec validation unresolved at `schemas/incident_proposed.sql:205-236`.
3. Termination eligibility is not fully specified per reason. The schema trigger at `schemas/incident_proposed.sql:76-85` checks only an open incident, an unclaimed Prepared attempt, matching record version and nondecreasing time. It does not define the required reason-specific controller-session, plan-expiry, approval/ownership rules. `docs/TERMINATION_REPOSITORY_MAPPING.md:5-9` requires reason-specific eligibility but does not state those rules. The exposed operation is `p3_draft.hpp:645-646`.
4. Incident `save()` transition validation cannot be implemented from a frozen complete table: `docs/BEHAVIOR_AND_GATES.md:72-73` says the exact transition table remains under review, and `p3_draft.hpp:732-739` likewise says exact transition rules remain under review.

Until these artifacts/policies are approved, Incident save/load, dispatch claims, prepared-attempt termination, incident history, and Incident-store tests are marked **BLOCKED**. They are not skipped as passing. Cross-store path-alias validation (Windows W26) is also **BLOCKED** because it requires two configured stores; the Incident store is not implemented. This branch does not claim that booking-only checks prove distinct Booking/Incident file identity.

## Verification limits

- W25 (macOS ARM64) is outside the Windows x64 assignment and remains NOT RUN.
- Windows repository smoke tests are developer evidence, not the independent acceptance run. Formal owner acceptance remains pending.
- Process-kill tests do not establish power-loss durability.
- BookingBackend currently has only a minimal entry point and no approved database-path/configuration or BookingService/HTTP routes to compose. The repository is compiled into that executable and exercised by the standalone harness; the entry point is not given a guessed file path or success-shaped service stub. The desktop target likewise has no SQLite-backed implementation, so it was not given a dummy SQLite link dependency.
- No Incident implementation or unresolved Incident policy is included in the Booking handoff.
