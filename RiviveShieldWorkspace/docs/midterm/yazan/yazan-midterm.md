# Yazan Ganem | יזן גאנם — Midterm Deliverables (Updated v2 — Aligned with Samy `f5b52e3`)

**Status:** In Progress (Keep **In Progress** until Samy, Ameen, Rawaa, and Usama finalize integration and candidate SHA)
**Working Baseline:** `b3f2ff4` (working reference only; includes `RS-15` revert `d7c7bf9e`; NOT the final candidate SHA)
**Samy Requirements & UC Reference:** `docs/midterm/samy` @ `f5b52e342d34bcfc97aa51db9d4dd58b933aa9f1`
**Scope Rules:** Planned acceptance test cases are unexecuted and separate from any executed test; prior feasibility/library checks are NOT integrated system acceptance tests; `RS-15` is reverted on baseline; `RS-17` is design review only.

---

## 1. Acceptance Matrix & Traceability Map (Aligned v2)

| TC-ID | Test / Item | Story & UC Ref | Design / Code Ref | Status / Scope Note |
| :--- | :--- | :--- | :--- | :--- |
| **AT-01** | Valid study-room booking & idempotent retry | `US-01` | `p3_draft.hpp`, `BookingBackend.cpp` | Planned / unexecuted |
| **AT-02** | Overlapping slot or conflicting request ID rejection | `US-01` | `p3_draft.hpp`, `BookingBackend.cpp` | Planned / unexecuted |
| **AT-03** | Invalid / malformed input & HTTP error handling | `US-01` | `p3_draft.hpp`, `BookingBackend.cpp` | Planned / unexecuted |
| **AT-04** | Booking storage error & rollback safety | `US-01` | `p3_draft.hpp`, `BookingBackend.cpp` | Planned / unexecuted |
| **AT-05** | Reverted feature boundary (`RS-15` exclusion check) | `US-02` / `UC-01` | Baseline `b3f2ff4` (`d7c7bf9e`) | Reverted on baseline; inactive unless re-introduced & verified |
| **AT-06** | Passive monitor, rule-based diagnosis & incident record creation | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; prior feasibility checks not integrated tests |
| **AT-07** | Operator approval & durable dispatch claim before recovery | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; enforces single durable claim |
| **AT-08** | Independent verification & confirmed persistence before `Recovered` | `US-02` / `UC-01` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; `Recovered` blocked until persistence succeeds |
| **AT-09** | `UC-01` Alternative Flow A: Operator rejection / approval timeout | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft | Planned / unexecuted; aborts recovery cleanly |
| **AT-10** | `UC-01` Alternative Flow B: Recovery action or independent verification failure | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft | Planned / unexecuted; transitions to failed/escalated state |
| **AT-11** | `UC-01` Alternative Flow C: Inconclusive verification or persistence error | `US-02` / `UC-01` | `p3_draft.hpp` & Sequence Draft | Planned / unexecuted; marks outcome inconclusive (never `Recovered`) |
| **AT-12** | Inspect application status, activity & incident history (including uncertain outcomes) | `US-03` | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; read-only inspection & history view |
| **RS-17** | Design review item (architecture & sequence alignment) | `US-01`–`US-03`, `UC-01` | `p3_draft.hpp` & Sequence Draft | Design review only; card **stays In Progress** |

---

## 2. Sequence Diagram — `UC-01` (Aligned with `US-02` & Alternative Flows A/B/C)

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
    Core->>Store: Persist incident (status: DIAGNOSED / PENDING_APPROVAL)
    Store-->>Core: Incident ID confirmed
    Core-->>UI: Present diagnosis & recovery proposal

    Note over Operator,Core: Step 1 — Explicit Operator Approval
    Operator->>UI: Review proposal & submit decision
    UI->>Core: Forward operator decision

    alt Alternative Flow A: Operator Rejects or Approval Times Out
        Core->>Store: Persist decision (status: REJECTED / ABORTED)
        Store-->>Core: Persisted
        Core-->>UI: Show incident closed without execution
    else Main Flow: Operator Approves Recovery
        Note over Core,Store: Step 2 — Durable Dispatch Claim
        Core->>Store: Acquire durable dispatch claim (atomic lock/lease)
        Store-->>Core: Claim granted & durably persisted

        Note over Core,Target: Step 3 — Execute Recovery & Independent Verification
        Core->>Target: Execute bounded recovery action
        Target-->>Core: Action response
        Core->>Target: Run independent verification probe
        Target-->>Core: Probe result

        alt Main Flow: Verification Passed
            Note over Core,Store: Step 4 — Confirmed Persistence BEFORE Recovered
            Core->>Store: Persist verification proof & state = RECOVERED
            alt Persistence Confirmed
                Store-->>Core: Commit OK
                Core-->>UI: Display status: RECOVERED
            else Alternative Flow C2: Persistence Error
                Store-->>Core: Storage write failed
                Core-->>UI: Display status: INCONCLUSIVE (persistence unconfirmed)
            end
        else Alternative Flow B: Recovery or Verification Failed
            Core->>Store: Persist failure details (status: FAILED / ESCALATED)
            Store-->>Core: Commit OK
            Core-->>UI: Display status: FAILED (escalate to operator)
        else Alternative Flow C1: Inconclusive Verification Outcome
            Core->>Store: Persist uncertain probe result (status: INCONCLUSIVE)
            Store-->>Core: Commit OK
            Core-->>UI: Display status: INCONCLUSIVE (manual check required)
        end
    end