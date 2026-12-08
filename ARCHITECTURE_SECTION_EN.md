# Rivive Shield — Architecture subsection (midterm integration review draft)

**Status:** Documentation draft for Ameen/Rawaa/Usama human review; not a new design approval or implementation acceptance.  
**Reference baseline:** P3-R2 (owner adopted 2026-11-13); RS-06 reviewed declarations accepted on `a13ac947`, merged to `main` in PR #3 at `2f9267f` (per recorded RS-07 decision).  
**Source:** `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/` at the supplied `main` ZIP; this ZIP is a snapshot without `.git` history. Its byte-for-byte identity to the tagged merge commit has **not been independently established**. Recheck the pinned Git tree before final acceptance.

## Components and ownership

**Browser and booking application.** React executes in the browser; an independently running native C++ booking backend serves the compiled React assets and approved booking HTTP routes. BookingHttpServer routes requests to BookingService and the reviewed BookingRepository abstraction. SqliteBookingRepository owns the **booking** SQLite store. Booking requests are validated, overlap-preventing, atomic and idempotent under the reviewed booking contract. The booking application has no monitoring-specific callback, does not link the desktop incident core, and continues independently when the controller exits.

**Desktop and incident core.** The separate C++/wxWidgets desktop controller presents published status, activity, the active incident/approval process, and paged incident history. WxDesktopView and DesktopPresenter handle presentation/queued user intentions. ControllerRuntime manages background execution and shutdown. IncidentOrchestrator coordinates incident lifecycle, DiagnosticAgent and PlanPolicy, explicitly authorized execution through RepairExecutor, and independent verification through RecoveryVerifier/DatabaseVerifier. SqliteIncidentRepository owns a **distinct** durable incident SQLite database; it must not be substituted for the booking store. A diagnosed issue or observed network event alone does not authorize corrective action.

**Bounded passive observation.** Behind the desktop monitoring boundary, PcapLoopbackCapture, TcpStreamDecoder and HttpSessionTracker transform authorized localhost traffic into **bounded observation metadata** for Monitor and the incident core. Parsing may touch temporary packet/request bytes, but HTTP bodies, URLs and headers are not persisted as incident evidence. Loss, incomplete flows, unknown ownership, resource-bound exceedance or missing traffic preserve uncertainty rather than implying success, cause or permission to force-stop.

**OS-specific processes and remote boundary.** Reviewed platform adapters manage owned local processes and optional connection snapshots on Windows/macOS behind common contracts. A current PID or endpoint snapshot does not prove packet ownership. Destructive actions target only the configured, proven-owned process after the exact plan and target receive independent operator approval. Oracle/remote operation requires a later reviewed remote-management design; successful loopback tests do not establish remote monitoring or control.

**Concurrency, shutdown and verification.** UI-thread callbacks render published view data and queue requests; they do not perform database or capture waits. During controller shutdown, stop monitoring and join the worker before releasing resources; the independent booking backend remains running. A force-stop does not make an incident Recovered. Verify the booking database with all writers stopped, obtain separate approval for later startup where applicable, then require later functional verification. Distinguish durable dispatch claim from attempted or confirmed execution; do not replay uncertain work.

## Design dependencies and outstanding technical risks

- Exact class signatures/relationships are governed by `EXACT_CATALOG.md`, `p3_draft.hpp`, and `*_exact.puml`, not by the schematic architecture diagram. `DesktopPresenter` references both `ControllerRuntime` and `IncidentOrchestrator` in exact UML; a simplified architectural arrow is not a declaration override.
- Approved HTTP wire shapes and policy gates must be read from the later RS-06 booking contract and `BEHAVIOR_AND_GATES.md`, with historical comments in earlier files understood as historical.
- Timeout/resource thresholds and exact platform-specific capture, shutdown, identity and persistence behavior must be verified during real implementation; prototypes are insufficient.
- SQLite transaction rollback, duplicate IDs, corrupt/missing files, WAL/recovery scenarios, and stop-with-writers-gone verification require implementation and tests.
- Unsupported traffic, dropped packets and partial HTTP must remain Unknown/INCONCLUSIVE, never silently healthy; no packet-to-PID proof is claimed.
- Windows and macOS syntax/prototype findings are platform-specific; full browser/backend/desktop integration, native acceptance and remote Oracle testing remain unverified.

## Figures and class-diagram source references

- Figure A: `diagrams/architecture.png` and editable Graphviz source `diagrams/architecture.dot` (copied unchanged). Its **DRAFT / Mac pending** banner is historical text; do not silently alter the approved source to make it read as fresh acceptance.
- Exact class UML source is **seven PlantUML files**: `booking_exact.puml`, `incident_exact.puml`, `monitor_exact.puml`, `process_exact.puml`, `recovery_exact.puml`, `ui_exact.puml`, `values_exact.puml`. These are domain slices, not a verified single monolithic class.png. Render them or cite them as separate sections. Match to `references/EXACT_CATALOG.md` and `references/p3_draft.hpp` before final report inclusion.

**Integration disposition:** REVIEW DRAFT — Requires Ameen human verification, Rawaa diagram integration review and Usama final review. No commit made by this package.
