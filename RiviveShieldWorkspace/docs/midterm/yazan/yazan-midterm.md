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
| **AT-07** | Operator approval & durable dispatch claim (including unconfirmed claim guard) | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; blocks execution & preserves durable state (`NeedsReview`) if claim is unconfirmed |
| **AT-08** | Independent verification (new process, DB integrity, functional behavior) & confirmed persistence before `Recovered` | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; `Recovered` blocked until all 3 independent checks + persistence succeed |
| **AT-09** | `UC-01` Alternative Flow A: Operator rejection -> `Declined` & durable closure guards (no auto-close) | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; rejection transitions to `Declined` and enforces durable closure guards before closing |
| **AT-10** | `UC-01` Alternative Flow B: Failure, insufficient evidence, uncertainty, or persistence error -> `NeedsReview` (no auto-retry) | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; preserves durable state in `NeedsReview` without re-execution |
| **AT-11** | `UC-01` Alternative Flow C: Force-stop (independent approval) -> `NeedsReview` -> SQLite check after all writers stop -> new Start plan & approval | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; enforces writer-quiesced SQLite check and fresh Start approval cycle |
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
    participant Store as SQLite Incident & Dispatch Store
    participant Target as Monitored Service / App

    Note over Core,Target: Passive Monitoring & Diagnosis (US-02 / UC-01)
    Target-->>Core: Health / telemetry anomaly detected
    Core->>Core: Run rule-based diagnosis
    Core->>Store: Persist incident (P3-R2 initial state)
    Store-->>Core: Incident ID confirmed
    Core-->>UI: Present diagnosis & bounded recovery plan

    Note over Operator,Core: Step 1 — Explicit Operator Approval
    Operator->>UI: Review plan & submit decision
    UI->>Core: Forward operator decision

    alt Alternative Flow A: Operator Rejects Plan
        Core->>Store: Persist state = Declined (do NOT auto-close)
        Store-->>Core: Declined state persisted
        Core->>Store: Evaluate durable closure guards
        alt Durable Closure Guards Satisfied
            Store-->>Core: Guards satisfied -> closure permitted
            Core-->>UI: Display status: Declined (closed under guards)
        else Durable Closure Guards Not Satisfied
            Store-->>Core: Guards unmet -> remain open in Declined
            Core-->>UI: Display status: Declined (open pending closure guards)
        end

    else Alternative Flow C: Force-Stop Path (Independent Approval)
        Operator->>UI: Request / grant independent approval for Force-Stop
        UI->>Core: Forward independent Force-Stop approval
        Core->>Store: Persist Force-Stop authorization & claim
        Store-->>Core: Confirmed
        Core->>Target: Execute bounded Force-Stop
        Target-->>Core: Process / writers stopped
        Core->>Store: Transition state = NeedsReview (durable, no auto-retry)
        Store-->>Core: Persisted (NeedsReview)
        Core->>Store: Verify all writers stopped & run SQLite integrity check
        Store-->>Core: SQLite check result (writers quiesced)
        Core-->>UI: Status: NeedsReview — require new Start plan & new operator approval
        Operator->>UI: Submit & approve new Start plan
        UI->>Core: Forward new Start plan & new approval (enters fresh recovery cycle)

    else Main Flow: Operator Approves Standard Recovery
        Note over Core,Store: Step 2 — Durable Dispatch Claim
        Core->>Store: Acquire durable dispatch claim (atomic lease)
        alt Dispatch Claim Unconfirmed / Storage Error
            Store-->>Core: Claim unconfirmed
            Core->>Store: Preserve durable state = NeedsReview (no execution / no retry)
            Core-->>UI: Display status: NeedsReview (dispatch claim unconfirmed)
        else Dispatch Claim Confirmed
            Store-->>Core: Claim confirmed & persisted

            Note over Core,Target: Step 3 — Execute Recovery & Triple Independent Verification
            Core->>Target: Execute bounded recovery action
            Target-->>Core: Action response
            Core->>Target: Independent Check 1: Verify new process health
            Target-->>Core: New process status
            Core->>Store: Independent Check 2: Verify database integrity
            Store-->>Core: DB integrity status
            Core->>Target: Independent Check 3: Verify functional behavior
            Target-->>Core: Functional probe result

            alt Main Flow: All 3 Independent Checks Passed
                Note over Core,Store: Step 4 — Confirmed Persistence BEFORE Recovered
                Core->>Store: Persist verification proof & transition state = Recovered
                alt Persistence Confirmed
                    Store-->>Core: Commit OK
                    Core-->>UI: Display status: Recovered
                else Alternative Flow B (Persistence Error)
                    Store-->>Core: Persistence failed (durable state preserved)
                    Core-->>UI: Display status: NeedsReview (no auto re-execution)
                end
            else Alternative Flow B: Failure, Insufficient Evidence, or Uncertainty
                Core->>Store: Persist diagnostic evidence & transition state = NeedsReview (no auto-retry)
                Store-->>Core: Commit OK
                Core-->>UI: Display status: NeedsReview (durable state preserved)
            end
        end
    end