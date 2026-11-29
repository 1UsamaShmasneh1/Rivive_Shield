# Yazan Ganem — Midterm Deliverables (Draft)
- **Status:** In Progress (Keep **In Progress** until Samy, Ameen, Rawaa, and Usama finalize their parts and candidate SHA)
- **Working baseline:** `b3f2ff4` (working reference only; includes `RS-15` revert `d7c7bf9e`; NOT the final candidate SHA)
- **Scope rules:** Planned test cases are unexecuted and separate from any executed test; prior feasibility/library checks are NOT integrated system acceptance tests; `RS-15` is reverted on baseline; `RS-17` is design review only.

## 1. Acceptance Matrix & Traceability (Initial Draft — Pending Samy & Ameen)
| TC-ID | Test / Item | Initial Ref (`US` / `UC`) | Design Ref | Status / Gap |
| :--- | :--- | :--- | :--- | :--- |
| `AT-01` | Valid booking & idempotent retry | `US-01`–`US-03`, `UC-01` (pending Samy) | `p3_draft.hpp`, `BookingBackend.cpp` | Planned / unexecuted; story & alt mapping pending Samy |
| `AT-02` | Overlapping slot or conflicting request ID rejection | `US-01`–`US-03`, `UC-01` (pending Samy) | `p3_draft.hpp` | Planned / unexecuted; alt mapping pending Samy |
| `AT-03` | Invalid / malformed input rejection | `US-01`–`US-03`, `UC-01` (pending Samy) | `p3_draft.hpp` | Planned / unexecuted; alt mapping pending Samy |
| `AT-04` | Storage error & rollback safety | `US-01`–`US-03`, `UC-01` (pending Samy) | `p3_draft.hpp`, `BookingBackend.cpp` | Planned / unexecuted; prior feasibility checks not integrated tests |
| `AT-05` | Reverted feature boundary (`RS-15`) | `UC-01` / `US-01`–`US-03` (pending Samy) | Baseline `b3f2ff4` (`d7c7bf9e`) | Reverted on baseline; inactive unless re-introduced & verified |
| `AT-06` | Passive monitor, rule-based diagnosis & separate incident store | `UC-01` / `US-01`–`US-03` (pending Samy) | `p3_draft.hpp`, `RiviveShield.cpp` | Planned / unexecuted; prior library checks not integrated tests |
| `AT-07` | Explicit approval, inconclusive fallback & recovery check | `UC-01` / `US-01`–`US-03` (pending Samy) | `p3_draft.hpp` | Planned / unexecuted; manual review & Samy/Ameen pending |
| `RS-17` | Design review item | `UC-01` / `US-01`–`US-03` (pending Samy) | `p3_draft.hpp` & sequence draft | Design review only; card stays **In Progress** |

## 2. Sequence Diagram Draft (Planned Design Flow — Pending Manual Review)
```mermaid
sequenceDiagram
    autonumber
    actor Op as Operator
    participant UI as Booking Client
    participant Booking as Booking Server / Service / SQLite
    participant Mon as Monitor (Passive Observation)
    participant Orch as IncidentOrchestrator & Diagnosis
    participant IncDB as Incident Store (Separate DB)
    participant Wx as Desktop UI / Presenter / Runtime

    UI->>Booking: Submit booking request (UC-01 / US-01..US-03 initial)
    Booking->>Booking: Validate input & contract rules
    alt Valid & available (or idempotent retry)
        Booking-->>UI: Created / prior booking response
    else Invalid / conflict / error
        Booking-->>UI: Rejected / error response (safe state)
    end

    Note over Mon,Booking: Passive observation only; no synthetic probes; no AI in product

    Mon->>Orch: Enqueue observation evidence
    Orch->>Orch: Evaluate compiled rules & policy
    Orch->>IncDB: Persist incident state (separate from booking DB)
    Orch-->>Wx: Publish view snapshot

    alt Explicit operator approval on valid plan
        Op->>Wx: Submit explicit approval
        Wx->>Orch: Enqueue approval
        Orch->>Orch: Revalidate & claim single dispatch
        Orch->>Mon: Execute allowlisted action & verify recovery
        Orch->>IncDB: Persist outcome
        Orch-->>Wx: Publish updated view
    else Missing/invalid approval or inconclusive check
        Orch->>IncDB: Retain non-recovered state (no unapproved action / no auto-retry)
        Orch-->>Wx: Publish updated view
    end