# Yazan Ganem (يزن غانم) — Midterm Deliverables

- **Status:** `In Progress` (Keep `In Progress` until Rawaa uploads the unified midterm package and link/coverage verification completes on the candidate SHA)
- **Sequence Alignment Anchor:** `49cef2c` (Retained as-is — do not re-edit `UC-01` sequence flow)
- **Scope Policy:** All acceptance cases below are `Planned / Not Run` (planned acceptance specifications not yet executed as test runs)

---

## 1. UC-01 Sequence Diagram (Aligned to `49cef2c`)

> Sequence flow on commit `49cef2c` is preserved intact and referenced without re-editing.

```mermaid
sequenceDiagram
    autonumber
    actor User as User / Operator
    participant UI as RiviveShield UI / CLI
    participant Ctrl as State & Recovery Controller
    participant SQLite as SQLite Store (Read-Only Probe)
    participant Store as Persistence & Incident Log

    Note over Ctrl,SQLite: Aligned to commit 49cef2c (P3-R2 state policy & safe transitions)
    User->>UI: Trigger action / Force-stop / Inspect status
    UI->>Ctrl: Dispatch command request
    Ctrl->>SQLite: Execute read-only state/integrity check
    SQLite-->>Ctrl: Return read-only state snapshot
    alt Guard / Precondition Valid & Persisted
        Ctrl->>Store: Commit state / incident / recovery record
        Store-->>Ctrl: Confirm durable persistence
        Ctrl-->>UI: Return verified state & observable outcome
        UI-->>User: Display updated status / outcome
    else Missing Evidence / Conflict / Persistence Failure
        Ctrl->>Store: Record diagnostic / non-retryable outcome (e.g., NeedsReview / Declined)
        Store-->>Ctrl: Confirm diagnostic record
        Ctrl-->>UI: Return safe fallback state (no blind retry)
        UI-->>User: Display clear status & reason
    end