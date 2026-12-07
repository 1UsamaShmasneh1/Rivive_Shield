# Yazan Ganem | יזן גאנם — Midterm Deliverables (Final Alignment — Synced with Samy `7f4ef96`)

**Status:** In Progress (Keep **In Progress** until Samy, Ameen, Rawaa, and Usama finalize integration and candidate SHA)
**Working Baseline:** `b3f2ff4` (working reference only; includes `RS-15` revert `d7c7bf9e`; NOT the final candidate SHA)
**Samy Requirements & UC Reference:** `docs/midterm/samy` @ `7f4ef96` (P3-R2 State Policy & Original UC-01 Flows)
**Scope Rules:** Planned acceptance test cases are unexecuted and separate from any executed test; prior feasibility/library checks are NOT integrated system acceptance tests; `RS-15` is reverted on baseline; `RS-17` is design review only.

---

## 1. Acceptance Matrix & Traceability Map (Aligned with Samy `7f4ef96`)

| TC-ID | Test / Item | Story & UC Ref | Design / Code Ref | Status / Scope Note |
| :--- | :--- | :--- | :--- | :--- |
| **AT-01** | Valid study-room booking & idempotent retry | `US-01` | `p3_draft.hpp`, `BookingBackend.cpp` | Planned / unexecuted |
| **AT-02** | Overlapping slot or conflicting request ID rejection | `US-01` | `p3_draft.hpp`, `BookingBackend.cpp` | Planned / unexecuted |
| **AT-03** | Invalid / malformed input & HTTP error handling | `US-01` | `p3_draft.hpp`, `BookingBackend.cpp` | Planned / unexecuted |
| **AT-04** | Booking storage error & rollback safety | `US-01` | `p3_draft.hpp`, `BookingBackend.cpp` | Planned / unexecuted |
| **AT-05** | Reverted feature boundary (`RS-15` exclusion check) | `US-02` / `UC-01` | Baseline `b3f2ff4` (`d7c7bf9e`) | Reverted on baseline; inactive unless re-introduced & verified |
| **AT-06** | Passive monitor, rule-based diagnosis & incident record creation | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; prior feasibility checks not integrated tests |
| **AT-07** | Main Flow order: Stopped writers -> Read-only SQLite check -> Prepare Start plan -> Approval -> Exact-plan validation -> Atomic Claim + Executing -> Start | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; blocks continuation if any check fails and retains last confirmed durable state with `uncertainty` per P3-R2 |
| **AT-08** | Main Flow completion: Start -> Verifying -> Independent verification -> Confirmed persistence -> Recovered | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; requires confirmed persistence before `Recovered`; retains last confirmed durable state with `uncertainty` on failure |
| **AT-09** | `UC-01` Alternative Flow A: Closure guards -> persist closed `Declined` & confirm closure persistence before display | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; evaluates closure guards before `Declined` and requires confirmed closure persistence before displaying `Declined`; keeps last confirmed durable state with `uncertainty` if guards fail or persistence fails |
| **AT-10** | `UC-01` Alternative Flow B: Failure, insufficient evidence, uncertainty, or persistence error -> `NeedsReview` (no auto-retry) | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; transitions to `NeedsReview` without auto-retry on diagnosed failure/uncertainty, or preserves last confirmed durable state with `uncertainty` when persistence fails |
| **AT-11** | `UC-01` Alternative Flow C: Confirm required Prepared termination via Incident Repository -> Invalidate old plan -> New Force-stop plan -> Independent approval -> Exact-plan validation -> Atomic Claim + Executing -> Force-stop -> Confirmed stop & persisted NeedsReview -> Read-only SQLite check (after writers stop, bound to stopped process generation) -> Main Flow with fresh Start plan and approval | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; Prepared termination occurs through Incident Repository before new claim; requires passing read-only SQLite check after all writers stop before fresh Start plan & approval; blocks continuation on any failed condition per P3-R2 |
| **AT-12** | Inspect application status, activity & incident history (including `Declined`, `NeedsReview`, and uncertain outcomes) | `US-03` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; read-only inspection & history view |
| **RS-17** | Design review item (P3-R2 state policy & sequence alignment) | `US-01`–`US-03`, `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Design review only; card **stays In Progress** |

---

## 2. Sequence Diagram — `UC-01` (Aligned with Samy `7f4ef96` & P3-R2 State Policy)

```mermaid
sequenceDiagram
    autonumber
    actor Operator
    participant UI as RiviveShield UI
    participant Core as Shield Orchestrator / Backend
    participant Repo as Incident Repository
    participant Store as SQLite Incident & Dispatch Store
    participant Target as Monitored Service / App

    Note over Core,Target: Passive Monitoring & Diagnosis (US-02 / UC-01)
    Target-->>Core: Health / telemetry anomaly detected
    Core->>Core: Run rule-based diagnosis
    Core->>Store: Persist incident & last confirmed durable state
    Store-->>Core: Incident ID & last confirmed durable state ack
    Core-->>UI: Present diagnosis & context

    alt Alternative Flow A: Operator Rejects Plan (Confirmed Closure Persistence Required)
        Operator->>UI: Reject recovery plan
        UI->>Core: Forward rejection
        Core->>Store: Evaluate closure guards before Declined
        alt Closure Guards Satisfied
            Store-->>Core: Closure guards satisfied
            Core->>Store: Persist closed state = Declined & confirm closure commit
            alt Closure Persistence Confirmed
                Store-->>Core: Closure commit confirmed
                Core-->>UI: Display status: Declined
            else Closure Persistence Failed
                Store-->>Core: Closure persistence failed
                Core-->>Store: Retain last confirmed durable state & flag uncertainty
                Core-->>UI: Report uncertainty#59; retain last confirmed durable state (block continuation)
            end
        else Closure Guards Not Satisfied
            Store-->>Core: Closure guards unmet
            Core-->>Store: Retain last confirmed durable state (block closing / continuation)
            Core-->>UI: Retain last confirmed durable state#59; closure guards unmet
        end

    else Alternative Flow C: Force-Stop Path
        Note over Repo,Target: 1. Confirm Prepared Termination via Incident Repository & Invalidate Old Plan
        Core->>Repo: Confirm required Prepared attempt termination through Incident Repository
        alt Prepared Termination Not Confirmed
            Repo-->>Core: Prepared termination unconfirmed
            Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
            Core-->>UI: Block Force-stop#59; retain last confirmed durable state & report uncertainty
        else Prepared Termination Confirmed
            Repo-->>Core: Prepared termination confirmed
            Core->>Repo: Invalidate old plan
            Repo-->>Core: Old plan invalidated

            Note over Operator,Core: 2. New Force-stop Plan -> Independent Approval -> Exact-Plan Validation -> Atomic Claim + Executing
            Core-->>UI: Present new Force-stop plan
            Operator->>UI: Grant independent approval for Force-stop plan
            UI->>Core: Forward independent Force-stop approval
            Core->>Core: Run exact-plan validation for Force-stop
            Core->>Store: Single transaction: commit atomic claim & state = Executing
            alt Plan Validation Failed or Atomic Claim + Executing Failed
                Store-->>Core: Validation failed or atomic claim + Executing failed
                Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
                Core-->>UI: Block Force-stop#59; retain last confirmed durable state & report uncertainty
            else Exact-Plan Validated & Atomic Claim + Executing Confirmed
                Store-->>Core: Atomic claim + Executing committed

                Note over Core,Store: 3. Force-stop -> Confirmed Stop & Persisted NeedsReview -> Read-Only SQLite Check -> Main Flow with Fresh Start Plan & Approval
                Core->>Target: Execute bounded Force-stop
                Target-->>Core: Stop result
                alt Stop Not Confirmed
                    Target-->>Core: Stop unconfirmed
                    Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
                    Core-->>UI: Block continuation#59; stop unconfirmed & report uncertainty
                else Stop Confirmed
                    Target-->>Core: Confirmed stop (writers stopped / stopped process generation)
                    Core->>Store: Persist state = NeedsReview
                    alt NeedsReview Persistence Confirmed
                        Store-->>Core: NeedsReview persisted
                        Core-->>UI: Status: NeedsReview (confirmed stop)
                        Core->>Store: Run read-only SQLite check after all writers stop (bound to stopped process generation)
                        alt Read-Only SQLite Check Failed / Uncertain
                            Store-->>Core: SQLite check failed / inconclusive
                            Core-->>Store: Retain last confirmed durable state & flag uncertainty (block fresh Start)
                            Core-->>UI: Block fresh Start#59; report uncertainty & retain last confirmed durable state
                        else Read-Only SQLite Check Passed
                            Store-->>Core: Read-only SQLite check passed
                            Note over Operator,Target: Proceed to Main Flow with fresh Start plan and approval
                            Core-->>UI: Present fresh Start plan
                            Operator->>UI: Approve fresh Start plan
                            UI->>Core: Forward fresh Start plan approval
                            Core->>Core: Run exact-plan validation for fresh Start plan
                            Core->>Store: Single transaction: commit atomic claim & state = Executing
                            alt Fresh Start Validation or Atomic Claim + Executing Failed
                                Store-->>Core: Failed / unconfirmed
                                Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
                                Core-->>UI: Block Start#59; retain last confirmed durable state & report uncertainty
                            else Fresh Start Claim + Executing Confirmed
                                Store-->>Core: Atomic claim + Executing committed
                                Core->>Target: Start target service
                                Target-->>Core: New process started
                                Core->>Store: Transition state = Verifying
                                Store-->>Core: Verifying persisted
                                Core->>Core: Run independent verification (SQLite check result + new process + functional behavior)
                                alt Independent Verification Passed
                                    Core->>Store: Persist verification proof & transition state = Recovered
                                    alt Persistence Confirmed
                                        Store-->>Core: Commit OK
                                        Core-->>UI: Display status: Recovered
                                    else Persistence Failed
                                        Store-->>Core: Persistence error
                                        Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
                                        Core-->>UI: Report uncertainty & retain last confirmed durable state
                                    end
                                else Failure / Insufficient Evidence / Uncertainty (Alternative Flow B)
                                    Core->>Store: Persist diagnostic evidence & transition state = NeedsReview (no auto-retry)
                                    alt NeedsReview Persistence Confirmed
                                        Store-->>Core: Commit OK
                                        Core-->>UI: Display status: NeedsReview (no auto-retry)
                                    else NeedsReview Persistence Failed
                                        Store-->>Core: Persistence error
                                        Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
                                        Core-->>UI: Report uncertainty & retain last confirmed durable state
                                    end
                                end
                            end
                        end
                    else NeedsReview Persistence Failed
                        Store-->>Core: Persistence error
                        Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
                        Core-->>UI: Report uncertainty & retain last confirmed durable state
                    end
                end
            end
        end

    else Main Flow: Stopped Writers -> Read-Only SQLite Check -> Prepare Start Plan -> Approval -> Exact-Plan Validation -> Atomic Claim + Executing -> Start -> Verifying -> Independent Verification -> Confirmed Persistence -> Recovered
        Note over Store,Target: Step 1 — Stopped Writers -> Read-Only SQLite Check
        Target-->>Core: Confirm writers stopped (stopped process generation)
        Core->>Store: Run read-only SQLite check (bound to stopped process generation)
        alt Read-Only SQLite Check Failed / Uncertain
            Store-->>Core: SQLite check failed / inconclusive
            Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
            Core-->>UI: Block Start flow#59; report uncertainty & retain last confirmed durable state
        else Read-Only SQLite Check Passed
            Store-->>Core: Read-only SQLite check passed

            Note over Operator,Store: Step 2 — Prepare Start Plan -> Approval -> Exact-Plan Validation -> Atomic Claim + Executing
            Core->>Core: Prepare Start plan
            Core-->>UI: Present Start plan for approval
            Operator->>UI: Approve Start plan
            UI->>Core: Forward Start plan approval
            Core->>Core: Run exact-plan validation for Start plan
            Core->>Store: Single transaction: commit atomic claim & state = Executing
            alt Missing/Invalid Approval, Plan Validation Failed, or Atomic Claim + Executing Failed
                Store-->>Core: Unconfirmed / failed
                Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
                Core-->>UI: Block Start#59; retain last confirmed durable state & report uncertainty
            else Exact-Plan Validated & Atomic Claim + Executing Confirmed
                Store-->>Core: Atomic claim + Executing committed

                Note over Core,Target: Step 3 — Start -> Verifying -> Independent Verification
                Core->>Target: Start target service
                Target-->>Core: New process running
                Core->>Store: Transition state = Verifying
                Store-->>Core: Verifying persisted
                Core->>Core: Run independent verification (prior read-only SQLite result + new process + functional behavior)

                alt Independent Verification Passed
                    Note over Core,Store: Step 4 — Confirmed Persistence -> Recovered
                    Core->>Store: Persist verification proof & transition state = Recovered
                    alt Confirmed Persistence Succeeded
                        Store-->>Core: Commit OK
                        Core-->>UI: Display status: Recovered
                    else Confirmed Persistence Failed
                        Store-->>Core: Persistence error
                        Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
                        Core-->>UI: Report uncertainty & retain last confirmed durable state
                    end
                else Failure / Insufficient Evidence / Uncertainty (Alternative Flow B)
                    Core->>Store: Persist diagnostic evidence & transition state = NeedsReview (no auto-retry)
                    alt NeedsReview Persistence Confirmed
                        Store-->>Core: Commit OK
                        Core-->>UI: Display status: NeedsReview (no auto-retry)
                    else NeedsReview Persistence Failed
                        Store-->>Core: Persistence error
                        Core-->>Store: Retain last confirmed durable state & flag uncertainty (block continuation)
                        Core-->>UI: Report uncertainty & retain last confirmed durable state
                    end
                end
            end
        end
    end
```

## 3. Draft acceptance procedures for human review

All cases below are **Planned / Not Run**. They are acceptance specifications, not execution results. Keep the baseline matrix above as the source for traceability. Use a Windows x64 lab fixture with synthetic data only; reconcile each draft procedure with the approved UC-01 and record any corrections before submission.

### AT-01 — US-01

- **Preconditions:** A clean, available slot in the lab fixture and a new request ID.
- **Steps:** Send a valid booking. Repeat it with the same request ID and same payload. Inspect the response and durable booking rows.
- **Expected observable result:** One durable booking; the replay refers to the original booking and does not add a row.

### AT-02 — US-01

- **Preconditions:** An existing booking and its request ID.
- **Steps:** Submit a different request ID for an overlapping slot, then reuse the original ID with a changed payload. Compare the database with the fixture.
- **Expected observable result:** Both conflicting requests are rejected without replacing or duplicating the original booking.

### AT-03 — US-01

- **Preconditions:** A clean booking fixture and an enabled local API.
- **Steps:** Send malformed JSON, then a syntactically valid request with an invalid interval. Inspect both responses and the booking store.
- **Expected observable result:** Client errors are observable, the service stays available, and neither invalid request creates a booking.

### AT-04 — US-01

- **Preconditions:** A disposable booking fixture with a known existing row and a controllable storage failure.
- **Steps:** Inject a write/commit failure during a new booking. Inspect the response, reopen the fixture, and compare rows to the baseline.
- **Expected observable result:** The API does not confirm the booking; no partially written booking persists and existing rows remain unchanged.

### AT-05 — US-02 / UC-01

- **Preconditions:** A checkout of the declared working baseline containing the RS-15 revert.
- **Steps:** Verify the revert is in history and review the supported route/UI list and report scope.
- **Expected observable result:** RS-15 is not represented as enabled, implemented or passed at this baseline.

### AT-06 — US-02 / UC-01

- **Preconditions:** An authorized lab-owned target and a synthetic condition covered by an approved diagnosis rule.
- **Steps:** Observe the target using passive monitoring; trigger the fixture and inspect the proposal and incident log without granting approval.
- **Expected observable result:** The incident retains evidence and the proposed decision; passive diagnosis does not start or force-stop the target.

### AT-07 — US-02 / UC-01

- **Preconditions:** A lab-owned target with confirmed stopped writers and an independent approver.
- **Steps:** Check SQLite read-only, prepare the exact Start plan, approve it, validate its unchanged identity, then claim and dispatch it. Repeat with stale approval.
- **Expected observable result:** The valid attempt claims once and records Executing before dispatch; the stale approval causes no dispatch.

### AT-08 — US-02 / UC-01

- **Preconditions:** An approved Start operation with a test target and an independent verification fixture.
- **Steps:** Observe Start and Verifying. Verify process identity and booking behavior. In a separate variant, fail final persistence.
- **Expected observable result:** Recovered appears only after independent verification and confirmed durable persistence. The failure variant reports uncertainty and retains the last confirmed state.

### AT-09 — US-02 / UC-01

- **Preconditions:** A prepared plan and closure-guard fixtures permitting or rejecting closure.
- **Steps:** Decline the plan in the permitted variant; verify persistence and only then display. Repeat with guard failure and persistence failure.
- **Expected observable result:** Declined is displayed only after confirmed permitted closure. Otherwise, retain the last confirmed state, report uncertainty as required, and do not dispatch.

### AT-10 — US-02 / UC-01

- **Preconditions:** Separate lab fixtures for failed verification, insufficient evidence, and failed persistence.
- **Steps:** Run each fixture; inspect the resulting durable state, user-facing status, and automatic retry count.
- **Expected observable result:** Where persistence succeeds, uncertain or failed verification remains NeedsReview. If persistence fails, the prior confirmed state remains with uncertainty. No auto-retry occurs.

### AT-11 — US-02 / UC-01

- **Preconditions:** A lab-owned target requiring explicit Force-stop and an existing prepared plan.
- **Steps:** Confirm termination of the old Prepared plan, invalidate it, prepare and independently approve the exact Force-stop plan, claim once, then confirm and persist the stopped outcome. After writers stop, verify SQLite read-only for that stopped generation; prepare and approve a fresh Start plan.
- **Expected observable result:** No duplicate dispatch or reused approval; failure of any guard blocks continuation. A fresh Start is admitted only after confirmed stop, durable outcome, matching successful SQLite check and new approval.

### AT-12 — US-03

- **Preconditions:** A fixture containing sample Declined, NeedsReview and uncertain incident outcomes.
- **Steps:** Open status, activity and incident history; inspect records and compare the store before and after display.
- **Expected observable result:** Records distinguish confirmed and uncertain outcomes. Inspection does not alter incidents or trigger recovery.
