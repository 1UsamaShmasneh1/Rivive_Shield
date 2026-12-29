"""Synthetic Windows CI smoke through the standalone BookingBackend process."""
import argparse
from contextlib import closing, contextmanager
from datetime import datetime, timedelta, timezone
import http.client
import json
import os
from pathlib import Path
import socket
import sqlite3
import subprocess
import tempfile
import time
import uuid


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def request(port, method, path, body=None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
    with closing(conn):
        payload = None if body is None else json.dumps(body)
        headers = {} if body is None else {"Content-Type": "application/json"}
        conn.request(method, path, body=payload, headers=headers)
        resp = conn.getresponse()
        return resp.status, json.loads(resp.read())


@contextmanager
def server(exe, path, room_id):
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    with subprocess.Popen(
        [str(exe), str(path), str(port)], cwd=exe.parent,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0,
    ) as child:
        try:
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                require(child.poll() is None, f"BookingBackend exited during startup ({child.returncode})")
                try:
                    status, payload = request(port, "GET", "/api/rooms")
                except OSError:
                    time.sleep(0.05)
                    continue
                require(status == 200 and any(room["id"] == room_id for room in payload["rooms"]),
                        "Unexpected localhost service; refusing to send a booking")
                require(child.poll() is None, "BookingBackend stopped after startup")
                break
            else:
                raise RuntimeError("BookingBackend readiness timed out")
            yield port
        finally:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait(timeout=5)


def utc(value):
    return value.isoformat(timespec="milliseconds").replace("+00:00", "Z")


def run(exe, schema):
    require(exe.is_file(), "BookingBackend executable is missing")
    room_id = "ci-room-" + uuid.uuid4().hex
    start = (datetime.now(timezone.utc) + timedelta(days=1)).replace(microsecond=0)
    data = {"requestId": "ci-booking", "roomId": room_id,
            "startsAt": utc(start), "endsAt": utc(start + timedelta(hours=1)), "label": "Synthetic CI"}
    with tempfile.TemporaryDirectory(prefix="rivive-rs26-") as tmp:
        db = Path(tmp) / "booking-ci.sqlite"
        with closing(sqlite3.connect(db)) as conn:
            conn.executescript(schema.read_text(encoding="utf-8"))
            conn.execute("PRAGMA user_version=1")
            conn.execute("INSERT INTO rooms(id,name) VALUES(?,?)", (room_id, "Synthetic room"))
            conn.commit()

        with server(exe, db, room_id) as port:
            require(request(port, "GET", "/api/bookings")[0] == 200, "Initial listing failed")
            status, payload = request(port, "POST", "/api/bookings", data)
            require(status == 201 and "booking" in payload, "New booking was not created")
            original = payload["booking"]
            require(original["id"] == data["requestId"] and original["createdAt"].endswith("Z"),
                    "Unexpected new booking identifiers or UTC time")
            status, payload = request(port, "POST", "/api/bookings", data)
            require(status == 200 and payload.get("booking") == original, "Same-process replay changed the receipt")
            status, payload = request(port, "POST", "/api/bookings", dict(data, requestId="ci-overlap"))
            require(status == 409 and payload["error"]["code"] == "BOOKING_OVERLAP", "Overlap was not refused")

        with server(exe, db, room_id) as port:
            status, payload = request(port, "GET", "/api/bookings")
            require(status == 200 and payload["bookings"] == [original], "Booking did not survive process restart")
            status, payload = request(port, "POST", "/api/bookings", data)
            require(status == 200 and payload.get("booking") == original, "Reopened replay changed the receipt")
        with closing(sqlite3.connect(db.as_uri() + "?mode=ro", uri=True)) as conn:
            rows = conn.execute("SELECT request_id FROM bookings ORDER BY request_id").fetchall()
            require(rows == [(data["requestId"],)], "Expected exactly one persistent booking row")

    print("PASS: actual loopback HTTP GET/POST, replay, overlap refusal, restart, one SQLite row.")
    print("NOT RUN: desktop UI, monitor, all local system acceptance and Oracle deployment.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--backend", required=True, type=lambda s: Path(s).resolve(strict=True))
    parser.add_argument("--schema", required=True, type=lambda s: Path(s).resolve(strict=True))
    args = parser.parse_args()
    run(args.backend, args.schema)
