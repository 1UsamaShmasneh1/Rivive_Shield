# RS-31 · Booking client review

A React booking client for the Windows x64 RS-08 backend. It loads rooms and bookings, submits UTC timestamps, and displays times in the browser's timezone. Before sending, the client saves the exact request JSON in this tab's session storage. Refreshing restores outstanding requests. Use **Retry** to send the original request manually. Only a matching 200 or 201 receipt clears its saved request. Keep this tab open until the receipt is confirmed.

If a saved request is unreadable, the client pauses new bookings to avoid assigning a second ID to a pending attempt. Other readable requests are still available for manual retry. If the saved bytes change after the page displays a request, reload and review the request before retrying.

When a clock change repeats a local time, choose the UTC offset separately for the start and end. Changing a time clears its previous choice. The client compares the resulting UTC instants and displays offsets near clock changes. A time skipped by the clock change must be corrected before submission. Retry always uses the stored UTC values, even if the device timezone has changed.

Use an **existing test SQLite store** initialized under the RS-08 schema; the backend does not create a database on startup. Start the reviewed BookingBackend.exe with the absolute test DB path and, for example, port 5088. From this folder with Node 24 and npm:

    npm ci --ignore-scripts
    npm test
    npm run build
    npm start -- 5088 5173

Open http://127.0.0.1:5173. The review server binds to loopback and forwards only the three booking routes. It never starts or restarts the backend. Manual persistence check: submit once, stop and restart BookingBackend using the same test DB and port, then reload and verify that the same record survives. Keep this dev server local; it is not an authenticated or public deployment.

For response-loss acceptance, use a fresh temporary SQLite database. In a browser test, intercept the first POST response after the backend returns 201. Record its booking, check the database contains one row, and drop the response before the page receives it. Reload the same tab and verify that both lists load with zero additional POSTs. Click **Retry** once. Check for the same request bytes, HTTP 200, the original booking including its creation time, one database row, and no pending request in the tab.

For the [booking contract](../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/docs/BOOKING_HTTP_CONTRACT.md) clock-change check, set the browser timezone to `Asia/Jerusalem`. On 25 October 2026 choose 01:30 at UTC+03:00 and 01:40 at UTC+02:00. The request should span 22:30Z to 23:40Z on 24 October. Check that leaving either offset unselected or entering 02:30 on 27 March 2026 sends zero POSTs.
