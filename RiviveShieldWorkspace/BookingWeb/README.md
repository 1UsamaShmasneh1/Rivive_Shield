# RS-31 · Booking client review

A narrow React booking client for the Windows x64 RS-08 backend. It loads available rooms and saved bookings, submits using the approved HTTP contract, displays times in the browser's timezone, and preserves the request ID for identical retries while the page stays open. After reload, check the booking list before manually retrying an uncertain request. No cancellation or recovery controls.

Use an **existing test SQLite store** initialized under the RS-08 schema; the backend does not create a database on startup. Start the reviewed BookingBackend.exe with the absolute test DB path and, for example, port 5088. From this folder with Node 24 and npm:

    npm ci --ignore-scripts
    npm test
    npm run build
    npm start -- 5088 5173

Open http://127.0.0.1:5173. The review server binds to loopback and forwards only the three booking routes. It never starts or restarts the backend. Manual persistence check: submit once, stop and restart BookingBackend using the same test DB and port, then reload and verify that the same record survives. Keep this dev server local; it is not an authenticated or public deployment.
