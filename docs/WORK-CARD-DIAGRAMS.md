# Rivive Shield · Work-card diagrams

**Planning views for P3-R2.** These diagrams clarify responsibilities and boundaries. They do not add classes, endpoints, permissions, acceptance criteria or claims of implementation. Windows x64 is the local acceptance scope; RS-26 is separate.

## RS-09 — Isolated fixtures

```mermaid
flowchart LR
    A["Choose a reviewed scenario"] --> B["Start isolated fixture with synthetic bookings"]
    B --> C["Exercise bounded failure or control"]
    C --> D["Observe externally and record outcome"]
    D --> E["Reset or clean up the isolated fixture"]
```

Keep the scenario selector out of diagnosis evidence. See the [scenario card](https://trello.com/c/oBygljPv) and [observation bounds](https://trello.com/c/4xui3soD).

## RS-20 — Local integration

```mermaid
flowchart LR
    Web["React booking UI"] -->|"Reviewed HTTP contract"| Backend["Independent C++ booking backend"]
    Backend --> BookDB[("Booking SQLite")]
    Backend -. "Bounded passive observations" .-> Monitor["Desktop monitor and incident core"]
    Monitor --> IncidentDB[("Separate incident SQLite")]
    Monitor --> Operator["wxWidgets operator approval"]
    Operator -->|"Exact approved plan only"| Owned["Owned target process"]
    Owned --> Verify["Independent verification"]
    Verify --> Monitor
```

The booking backend has no diagnostic callback dependency. For approval, force-stop and independent verification details, use the [reviewed UC-01 sequence](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md) and [behavior and gates](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/2f9267f23a058f3a6f6cdd29d240e6adf65129da/docs/design-proposals/Rivive_Shield_UML_Proposal_P3/docs/BEHAVIOR_AND_GATES.md).

## RS-26 — Deployment boundary and CI

```mermaid
flowchart LR
    Repo["GitHub repository"] --> CI["GitHub Actions: build and tests"]
    CI -. "Separate planned deployment" .-> API["Oracle booking backend and web"]
    Browser["Booking browser"] --> API
    API --> Booking[("Server-local booking SQLite")]
    Controller["Windows operator controller"] --> Incidents[("Operator-local incident SQLite")]
```

Stabilize localhost before the separate Oracle scope. This is not a deployment or a decision to extend the local observation contract to a remote host. CI does not imply production activation.

## RS-31 — React booking flow

```mermaid
sequenceDiagram
    actor U as Booking user
    participant W as React booking UI
    participant A as Independent C++ HTTP API
    participant D as Booking SQLite
    U->>W: Open booking view (browser or QR entry)
    U->>W: Submit selected booking
    W->>A: Send request per reviewed HTTP contract
    A->>A: Validate input and business rules
    A->>D: Perform booking operation where applicable
    D-->>A: Return storage outcome
    A-->>W: Return reviewed response or error
    W-->>U: Show the outcome
```

The frontend presents the result. Validation and storage stay in C++; neither the controller nor its incident store is a booking dependency. See [US-01 and AT-01–AT-04](https://github.com/1UsamaShmasneh1/Rivive_Shield/blob/d61029f71765ead5d22e827bf5b3a8fcd95f6167/RiviveShieldWorkspace/docs/midterm/yazan/yazan-midterm.md#at-01--us-01).
