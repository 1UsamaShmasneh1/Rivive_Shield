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
| **AT-07** | Operator approval, exact-plan validation & single-transaction atomic claim + `Executing` | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; atomic claim and `Executing` are recorded in a single transaction; blocks execution on missing approval or unconfirmed claim and retains last confirmed durable state with `uncertainty` |
| **AT-08** | Pre-`Start` SQLite check, new process running -> `Verifying` -> functional behavior & confirmed persistence before `Recovered` | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; includes required SQLite check before `Start`, transitions to `Verifying` after new process startup is confirmed, checks functional behavior, and requires confirmed persistence before `Recovered` (retains last confirmed durable state with `uncertainty` on persistence failure) |
| **AT-09** | `UC-01` Alternative Flow A: Closure guards -> persist closed `Declined` & confirm closure persistence before display | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; evaluates closure guards before `Declined` and requires confirmed closure persistence before displaying `Declined`; if closure persistence fails or guards are unmet, keeps last confirmed durable state with `uncertainty` / without closing |
| **AT-10** | `UC-01` Alternative Flow B: Failure, insufficient evidence, uncertainty, or persistence error -> `NeedsReview` (no auto-retry) | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; transitions to `NeedsReview` without auto-retry on diagnosed failure/uncertainty, or preserves last confirmed durable state with `uncertainty` when persistence fails |
| **AT-11** | `UC-01` Alternative Flow C: Force-stop with exact-plan validation, confirmed atomic claim, prior plan termination check, `NeedsReview`, writer-quiesced read-only SQLite check (bound to stopped process generation) -> new Start plan & approval | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft (`7f4ef96`) | Planned / unexecuted; enforces exact-plan validation + confirmed atomic claim + prior plan termination verification before executing Force-stop; blocks execution if prior plan termination is unconfirmed |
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
    Operator->>UI: Review prepared plan & submit decision
    UI->>Core: Forward operator decision

    alt Missing / Invalid Approval or Plan Validation Fails
        Core->>Core: Validate exact plan & operator approval
        Core-->>Store: Retain last confirmed durable state (block execution)
        Core-->>UI: Block execution; retain last confirmed durable state

    else Alternative Flow A: Operator Rejects Plan (Confirmed Closure Persistence Required)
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
                Core-->>UI: Report uncertainty; retain last confirmed durable state (not displayed as closed)
            end
        else Closure Guards Not Satisfied
            Store-->>Core: Closure guards unmet
            Core-->>Store: Retain last confirmed durable state (no closing)
            Core-->>UI: Retain last confirmed durable state (closure guards unmet)
        end

    else Alternative Flow C: Force-Stop Path (Exact-Plan Validation, Confirmed Atomic Claim & Prior Plan Termination)
        Operator->>UI: Request / grant independent approval for Force-Stop
        UI->>Core: Forward Force-Stop request & independent approval
        Core->>Core: Run exact-plan validation for Force-Stop
        Core->>Store: Commit atomic claim for Force-Stop (single transaction)
        alt Plan Validation Failed or Atomic Claim Unconfirmed
            Store-->>Core: Validation failed or atomic claim unconfirmed
            Core-->>Store: Retain last confirmed durable state & flag uncertainty (block Force-Stop)
            Core-->>UI: Block Force-Stop; retain last confirmed durable state & report uncertainty
        else Exact-Plan Validated & Atomic Claim Confirmed
            Store-->>Core: Atomic claim confirmed
            Core->>Target: Verify / execute required termination of prior plan & Prepared attempt
            Target-->>Core: Prior plan termination result
            alt Prior Plan Termination Not Confirmed
                Core-->>Store: Retain last confirmed durable state & flag uncertainty (block Force-Stop execution)
                Core-->>UI: Block Force-Stop execution; prior plan termination unconfirmed & flag uncertainty
            else Prior Plan Termination Confirmed
                Core->>Target: Execute bounded Force-Stop (stop writers / process generation)
                Target-->>Core: Process stopped (record stopped process generation)
                Core->>Store: Persist state = NeedsReview (no auto-retry)
                Store-->>Core: NeedsReview persisted
                Core->>Store: Run read-only SQLite check after all writers stop (bound to stopped process generation)
                alt Read-Only SQLite Check Passed
                    Store-->>Core: SQLite read-only check OK (bound to stopped process generation)
                    Core-->>UI: Ready for new Start plan & new operator approval
                    Operator->>UI: Submit & approve new Start plan
                    UI->>Core: Forward new Start plan & new approval (enters fresh recovery cycle)
                else Read-Only SQLite Check Failed / Uncertain
                    Store-->>Core: SQLite check failed or inconclusive
                    Core-->>Store: Retain last confirmed durable state & flag uncertainty (block new Start)
                    Core-->>UI: Block new Start; report uncertainty
                end
            end
        end

    else Main Flow: Exact-Plan Validation -> Single-Transaction Atomic Claim + Executing -> Pre-Start SQLite -> Verifying -> Recovered
        Core->>Core: Validate exact plan & operator approval
        Core->>Store: Execute single transaction: acquire atomic durable claim & record state = Executing
        alt Single Transaction Failed / Claim Unconfirmed
            Store-->>Core: Transaction failed / claim unconfirmed
            Core-->>Store: Retain last confirmed durable state & flag uncertainty (no execution / no auto-retry)
            Core-->>UI: Block execution; retain last confirmed durable state & report uncertainty
        else Single Transaction Confirmed (Atomic Claim + Executing Recorded)
            Store-->>Core: Atomic claim + Executing committed in single transaction

            Note over Core,Target: Step 2 — Required SQLite Check Before Start, New Process Running -> Verifying
            Core->>Store: Run required SQLite check before Start (bound to stopped process generation)
            alt Pre-Start SQLite Check Failed / Uncertain
                Store-->>Core: Pre-Start SQLite check failed / inconclusive
                Core->>Store: Transition state = NeedsReview (no auto-retry)
                Store-->>Core: NeedsReview persisted
                Core-->>UI: Display status: NeedsReview (pre-Start SQLite check failed)
            else Pre-Start SQLite Check Passed
                Store-->>Core: Pre-Start SQLite check OK
                Core->>Target: Start / recover target service & confirm new process running
                Target-->>Core: New process running confirmed
                Core->>Store: Transition state = Verifying
                Store-->>Core: Verifying persisted

                Note over Core,Target: Step 3 — Verifying Phase (Prior SQLite Result + New Process + Functional Behavior)
                Core->>Core: Correlate prior SQLite check result & new process health
                Core->>Target: Verify functional behavior
                Target-->>Core: Functional probe result

                alt All Verification Checks Passed
                    Note over Core,Store: Step 4 — Confirmed Persistence Before Recovered
                    Core->>Store: Persist verification proof & transition state = Recovered
                    alt Persistence Confirmed
                        Store-->>Core: Commit OK
                        Core-->>UI: Display status: Recovered
                    else Persistence Failed
                        Store-->>Core: Persistence error
                        Core-->>Store: Retain last confirmed durable state & flag uncertainty (no auto-retry)
                        Core-->>UI: Report uncertainty & retain last confirmed durable state
                    end
                else Alternative Flow B: Failure, Insufficient Evidence, or Uncertainty
                    Core->>Store: Persist diagnostic evidence & transition state = NeedsReview (no auto-retry)
                    alt NeedsReview Persistence Confirmed
                        Store-->>Core: Commit OK
                        Core-->>UI: Display status: NeedsReview (no auto-retry)
                    else NeedsReview Persistence Failed
                        Store-->>Core: Persistence error
                        Core-->>Store: Retain last confirmed durable state & flag uncertainty (no auto-retry)
                        Core-->>UI: Report uncertainty & retain last confirmed durable state
                    end
                end
            end
        end
    end