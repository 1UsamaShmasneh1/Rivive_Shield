# RS-26: Oracle demo release gates

**Status:** Windows bootstrap CI previously passed. The integrated Windows booking candidate now passes locally; see [CI evidence](RS-26-INTEGRATED-WINDOWS-CI.md). Hosted acceptance has not run. This is a release checklist, not an approval to
provision resources or deploy. Keep the existing P3-R2 APIs and ownership.

## Evidence already available

- Windows x64 build and actual BookingBackend bootstrap: [run 48146077384](https://github.com/1UsamaShmasneh1/Rivive_Shield/actions/runs/48146077384)
  at [f54ce38](https://github.com/1UsamaShmasneh1/Rivive_Shield/commit/f54ce383bc7c352e815a4868e59f4405d1b26bc9).
- Both executables linked; BookingBackend initialized SQLite and cpp-httplib.
  The scaffold returns immediately. It does not listen, serve React, or persist
  a booking. Do not promote this binary or equate build success with acceptance.

## Release prerequisites

| Gate | Required evidence | Current result |
|---|---|---|
| RS-24 durability | Booking and incident stores are distinct; schema, Windows durability and recovery evidence on the pinned revision | Pending |
| RS-08 backend | C++ process stays up and serves the reviewed HTTP API on localhost using the durable booking store | Windows review candidate: PASS on localhost. Monitor/system requirements remain separate. |
| RS-31 web | React built from the same release; browser exercises the same API, not mocks | Pending |
| RS-22 / RS-23 | Accepted Windows matrix and targeted reruns for defects on the release candidate | Pending |
| Hosted runtime | Approved Linux OS/architecture, matching compiled backend and dependencies, independently restarted in an isolated demo | Not run |
| Remote observation/control | Separate reviewed remote channel and acceptance; no implicit reuse of the local monitor or repair adapter | Not run |

## Localhost proof to run first

Use a new, disposable **booking** SQLite database on a known localhost port.
Use synthetic labels and a future UTC slot in a room returned by the API.
Record the full commit, platform, test time, process start/stop result and
sanitized responses. Use the [approved booking HTTP contract](design-proposals/Rivive_Shield_UML_Proposal_P3/docs/BOOKING_HTTP_CONTRACT.md),
not extra endpoints:

1. Start the booking process and confirm it stays alive. Verify GET /api/rooms
   and GET /api/bookings return HTTP 200 with the reviewed envelopes.
2. POST a valid booking (201). Send the identical request ID and payload again
   (200, identical booking and createdAt). Attempt an overlap using a distinct
   ID (409, BOOKING_OVERLAP) and verify the list still contains one booking.
3. Gracefully stop and restart with the same database directory. Confirm the
   booking and retry outcome survive, and that the incident store was untouched.
4. Run the browser flow against this real API. Keep the old scaffold CI smoke
   until the new runtime test is reviewed, then replace it rather than treating
   both as equivalent acceptance.

## Hosted proof after the prerequisites

- Use a dedicated approved demo target. Verify the tenancy/instance, account
  access, OS/architecture, capacity and cost before any change. Do not reuse
  another project's service, database, or credentials. No resource is assumed
  free or already available.
- Host only the booking API and web files; let the API write to server-local
  booking SQLite outside the versioned release. Keep operator and incident
  SQLite on Windows. Use restricted HTTPS access, least privilege, and a single
  database writer. Do not expose the SQLite file or use real student records.
- Verify archive digest, immutable source SHA and compatible schema; take a
  consistent SQLite backup and verify restoration into a separate location.
  Keep the prior runnable release. Bind the service privately first and confirm
  the hosted HTTP checks, synthetic persistence across restart and web flow
  before granting demo access.
- If startup, schema, persistence or health fails, keep access closed. Preserve
  evidence; restore the previous app only with its compatible database. Never
  restart an older app on an incompatible schema, or overwrite the sole backup.
  Recheck consistency and readiness before restoring access.
- Record real run URLs, source/hosted version, verified recovery result and
  Passed / Failed / Not Run by platform. This is the RS-27 handoff; checks that
  were not run stay open.
