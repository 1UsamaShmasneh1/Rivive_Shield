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
| **AT-07** | Operator approval, exact-plan validation & atomic durable claim before `Executing` | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; blocks execution without approval or confirmed claim; preserves last confirmed durable state with `uncertainty` if claim is unconfirmed |
| **AT-08** | Independent verification (prior read-only SQLite result tied to stopped process generation + new process + functional behavior) & confirmed persistence before `Recovered` | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; `Recovered` blocked unless all checks + persistence succeed; preserves last confirmed durable state with `uncertainty` on persistence failure |
| **AT-09** | `UC-01` Alternative Flow A: Evaluate all closure guards BEFORE persisting closed `Declined` state | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; `Declined` is a closed state under policy — if closure guards fail, keep last confirmed durable state without closing |
| **AT-10** | `UC-01` Alternative Flow B: Failure, insufficient evidence, uncertainty, or persistence error -> `NeedsReview` (no auto-retry) | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; transitions to `NeedsReview` without auto-retry on diagnosed failure/uncertainty, or preserves last confirmed durable state with `uncertainty` when persistence fails |
| **AT-11** | `UC-01` Alternative Flow C: Force-stop with independent approval, prior plan invalidation & `Prepared` attempt termination, `NeedsReview`, read-only SQLite check after all writers stop (bound to stopped process generation) -> new Start plan & approval | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; requires passing read-only SQLite check after all writers stop before new Start plan & approval |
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
    Core->>Store: Persist incident & last confirmed durable state
    Store-->>Core: Incident ID & last confirmed durable state ack
    Core-->>UI: Present diagnosis & prepared recovery plan

    Note over Operator,Core: Step 1 — Explicit Operator Approval & Exact-Plan Validation
    Operator->>UI: Review prepared plan & submit approval decision
    UI->>Core: Forward operator decision

    alt Missing / Invalid Approval or Plan Validation Fails
        Core->>Core: Validate exact plan & approval
        Core-->>Store: Keep last confirmed durable state (block execution)
        Core-->>UI: Block execution & show status (last confirmed durable state)

    else Alternative Flow A: Operator Rejects Plan (Closed State Requires Pre-Guards)
        Core->>Store: Evaluate ALL closure guards BEFORE persisting Declined
        alt All Closure Guards Satisfied
            Store-->>Core: Closure guards satisfied
            Core->>Store: Persist closed state = Declined
            Store-->>Core: Declined persisted
            Core-->>UI: Display closed status: Declined
        else Closure Guards Not Satisfied
            Store-->>Core: Closure guards unmet
            Core-->>Store: Retain last confirmed durable state (do NOT persist Declined / do NOT close)
            Core-->>UI: Keep last confirmed durable state (unclosed; guards unmet)
        end

    else Alternative Flow C: Force-Stop Path (Independent Approval & Quiesced SQLite)
        Operator->>UI: Request / grant independent approval for Force-Stop
        UI->>Core: Forward independent Force-Stop approval
        Core->>Core: Check prior plan invalidation conditions & terminate Prepared attempt if needed
        Core->>Target: Execute bounded Force-Stop (stop writers / process generation)
        Target-->>Core: Process stopped (record stopped process generation)
        Core->>Store: Persist state = NeedsReview
        Store-->>Core: NeedsReview persisted
        Core->>Store: Run read-only SQLite check AFTER all writers stop (bound to stopped process generation)
        alt Read-Only SQLite Check Passed
            Store-->>Core: SQLite read-only check OK (bound to stopped process generation)
            Core-->>UI: Ready for new Start plan & new operator approval
            Operator->>UI: Submit & approve new Start plan
            UI->>Core: Forward new Start plan & new approval (enters fresh recovery cycle)
        else Read-Only SQLite Check Failed / Uncertain
            Store-->>Core: SQLite check failed or inconclusive
            Core-->>Store: Retain last confirmed durable state / flag uncertainty (block new Start)
            Core-->>UI: Block new Start; show uncertainty / review state
        end

    else Main Flow: Approved Plan -> Exact-Plan Validation -> Atomic Durable Claim -> Executing
        Core->>Core: Validate exact plan & approval
        Core->>Store: Acquire atomic durable dispatch claim
        alt Atomic Durable Claim Unconfirmed / Storage Error
            Store-->>Core: Claim unconfirmed / persistence error
            Core-->>Store: Retain last confirmed durable state (block execution; no auto-retry)
            Core-->>UI: Block execution; preserve last confirmed durable state & report uncertainty
        else Atomic Durable Claim Confirmed
            Store-->>Core: Atomic durable claim confirmed
            Core->>Store: Transition state = Executing
            Store-->>Core: Executing persisted

            Note over Core,Target: Step 3 — Execute & Verify (Prior SQLite Result + New Process + Functional Behavior)
            Core->>Target: Execute bounded recovery action
            Target-->>Core: Action response
            Core->>Core: Correlate prior read-only SQLite check result (from stopped process generation)
            Core->>Target: Verify new process health
            Target-->>Core: New process status
            Core->>Target: Verify functional behavior
            Target-->>Core: Functional probe result

            alt Main Flow: All Verification Checks Passed
                Note over Core,Store: Step 4 — Confirmed Persistence BEFORE Recovered
                Core->>Store: Persist verification proof & transition state = Recovered
                alt Persistence Confirmed
                    Store-->>Core: Commit OK
                    Core-->>UI: Display status: Recovered
                else Persistence Failed
                    Store-->>Core: Persistence error
                    Core-->>Store: Retain last confirmed durable state (do NOT assume Recovered/NeedsReview saved)
                    Core-->>UI: Report uncertainty & retain last confirmed durable state (no auto-retry)
                end
            else Alternative Flow B: Failure, Insufficient Evidence, or Uncertainty
                Core->>Store: Persist diagnostic evidence & transition state = NeedsReview (no auto-retry)
                alt NeedsReview Persistence Confirmed
                    Store-->>Core: Commit OK
                    Core-->>UI: Display status: NeedsReview (no auto-retry)
                else NeedsReview Persistence Failed
                    Store-->>Core: Persistence error
                    Core-->>Store: Retain last confirmed durable state & flag uncertainty (no auto-retry)
                    Core-->>UI: Report uncertainty & retain last confirmed durable state (no auto-retry)
                end
            end
        end
    end