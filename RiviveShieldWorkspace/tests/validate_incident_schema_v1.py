"""Isolated smoke tests for the RS-24 review-only Incident schema proposal."""

from __future__ import annotations

import pathlib
import sqlite3
import sys
import tempfile
from collections.abc import Callable


SCHEMA = pathlib.Path(__file__).resolve().parents[1] / "docs" / "RS24_INCIDENT_SCHEMA_V1_REVIEW.sql"


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def expect_integrity_error(action: Callable[[], object], message: str) -> None:
    try:
        action()
    except sqlite3.IntegrityError:
        return
    raise AssertionError(message)


def database_snapshot(connection: sqlite3.Connection) -> tuple[object, ...]:
    schema = connection.execute(
        "SELECT type, name, tbl_name, sql FROM sqlite_master ORDER BY type, name"
    ).fetchall()
    user_tables = [
        row[0]
        for row in connection.execute(
            "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name"
        )
    ]
    rows = tuple(
        (table, connection.execute(f'SELECT * FROM "{table}" ORDER BY rowid').fetchall())
        for table in user_tables
    )
    return (schema, rows, connection.execute("PRAGMA user_version").fetchone())


def run_sql_initializer(connection: sqlite3.Connection) -> None:
    connection.execute("PRAGMA foreign_keys = ON")
    require(connection.execute("PRAGMA foreign_keys").fetchone()[0] == 1, "FK pragma did not enable")
    connection.executescript(SCHEMA.read_text(encoding="utf-8"))


def initialize_fresh(path: pathlib.Path) -> sqlite3.Connection:
    with path.open("xb"):
        pass
    connection = sqlite3.connect(path)
    run_sql_initializer(connection)
    require(connection.execute("PRAGMA foreign_keys").fetchone()[0] == 1, "schema script left FK pragma disabled")
    return connection


def insert_incident(connection: sqlite3.Connection, incident_id: str = "inc-synthetic", target_key: str = "fixture-target") -> None:
    connection.execute(
        "INSERT INTO incidents(incident_id,target_key,record_version,incident_revision,status,kind,detected_at_ms) "
        "VALUES(?,?,1,1,'Detected','DatabaseCheckFailed',1735689600000)",
        (incident_id, target_key),
    )


def test_fresh_initialization(directory: pathlib.Path) -> None:
    path = directory / "fresh.sqlite"
    connection = initialize_fresh(path)
    require(connection.execute("SELECT version FROM incident_schema_version WHERE singleton=1").fetchone() == (1,), "version marker mismatch")
    require(connection.execute("PRAGMA user_version").fetchone() == (1,), "user_version mismatch")
    require(connection.execute("PRAGMA foreign_keys").fetchone() == (1,), "FK pragma mismatch")
    require(connection.execute("PRAGMA journal_mode").fetchone()[0].lower() == "wal", "journal mode is not WAL")
    require(connection.execute("PRAGMA synchronous").fetchone() == (2,), "synchronous is not FULL")
    require(connection.execute("PRAGMA foreign_key_check").fetchall() == [], "fresh schema has FK violations")
    connection.close()


def assert_sql_refusal_preserves_state(connection: sqlite3.Connection, label: str) -> None:
    before = database_snapshot(connection)
    try:
        run_sql_initializer(connection)
    except sqlite3.IntegrityError as error:
        require(
            "incident_schema_requires_new_empty_database_user_version" in str(error),
            f"initializer rejected {label} for an unexpected reason: {error}",
        )
        if connection.in_transaction:
            connection.rollback()
    else:
        raise AssertionError(f"initializer accepted {label}")
    require(database_snapshot(connection) == before, f"initializer modified {label}")


def test_initialization_refusal(directory: pathlib.Path) -> None:
    version_only_path = directory / "unknown-version.sqlite"
    with version_only_path.open("xb"):
        pass
    version_only = sqlite3.connect(version_only_path)
    version_only.execute("PRAGMA user_version = 9")
    version_only.commit()
    assert_sql_refusal_preserves_state(version_only, "empty database with user_version=9")
    version_only.close()

    nonempty_path = directory / "sentinel.sqlite"
    with nonempty_path.open("xb"):
        pass
    nonempty = sqlite3.connect(nonempty_path)
    nonempty.execute("CREATE TABLE sentinel(value TEXT NOT NULL)")
    nonempty.execute("INSERT INTO sentinel VALUES('preserve-me')")
    nonempty.commit()
    assert_sql_refusal_preserves_state(nonempty, "non-empty database")
    nonempty.close()

    incompatible_path = directory / "incompatible.sqlite"
    with incompatible_path.open("xb"):
        pass
    incompatible = sqlite3.connect(incompatible_path)
    incompatible.execute("CREATE TABLE incidents(unexpected INTEGER)")
    incompatible.execute("INSERT INTO incidents VALUES(73)")
    incompatible.commit()
    assert_sql_refusal_preserves_state(incompatible, "incompatible schema")
    incompatible.close()

    repeated_path = directory / "repeated.sqlite"
    repeated = initialize_fresh(repeated_path)
    repeated.commit()
    assert_sql_refusal_preserves_state(repeated, "repeated initialization")
    repeated.close()


def test_constraints_and_guards(directory: pathlib.Path) -> None:
    connection = initialize_fresh(directory / "constraints.sqlite")
    insert_incident(connection)
    insert_incident(connection, "inc-closed", "other-target")
    connection.execute("UPDATE incidents SET status='Recovered',closed_at_ms=1735689601000 WHERE incident_id='inc-closed'")
    connection.commit()

    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO evidence(incident_id,evidence_id,ordinal,observed_at_ms,kind,metadata_json) VALUES('missing','ev-x',0,0,'Process','{}')"
        ),
        "foreign key allowed orphan evidence",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO incidents(incident_id,target_key,record_version,incident_revision,status,kind,detected_at_ms) "
            "VALUES('inc-duplicate-target','fixture-target',1,1,'Detected','DatabaseCheckFailed',0)"
        ),
        "partial unique active-target index allowed duplicate open target",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO incidents(incident_id,target_key,record_version,incident_revision,status,kind,detected_at_ms,unresolved_effects) "
            "VALUES('inc-invalid-effect','other','1',1,'Detected','DatabaseCheckFailed',0,2)"
        ),
        "unresolved_effects accepted value outside 0/1",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO incidents(incident_id,target_key,record_version,incident_revision,status,kind,detected_at_ms) "
            "VALUES('inc-invalid-status','other','1',1,'Invented','DatabaseCheckFailed',0)"
        ),
        "status CHECK accepted an unknown value",
    )
    expect_integrity_error(
        lambda: connection.execute("DELETE FROM incidents WHERE incident_id='inc-synthetic'"),
        "incident delete guard did not fire",
    )
    expect_integrity_error(
        lambda: connection.execute("UPDATE incidents SET target_key='changed' WHERE incident_id='inc-synthetic'"),
        "incident identity guard did not fire",
    )
    connection.rollback()
    connection.close()


def test_integer_storage_and_boundaries(directory: pathlib.Path) -> None:
    connection = initialize_fresh(directory / "integer-types.sqlite")
    insert_incident(connection)
    int64_min = -9_223_372_036_854_775_808
    int64_max = 9_223_372_036_854_775_807
    connection.execute(
        "INSERT INTO evidence VALUES(?,?,?,?,?,?)",
        ("inc-synthetic", "ev-min-time", int64_max, int64_min, "Process", "{}"),
    )
    connection.execute(
        "INSERT INTO evidence VALUES(?,?,?,?,?,?)",
        ("inc-synthetic", "ev-max-time", int64_max - 1, int64_max, "Http", "{}"),
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO incidents(incident_id,target_key,record_version,incident_revision,status,kind,detected_at_ms) "
            "VALUES('inc-fractional-version','target-fractional',1.5,1,'Detected','DatabaseCheckFailed',0)"
        ),
        "fractional record_version accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO incidents(incident_id,target_key,record_version,incident_revision,status,kind,detected_at_ms) "
            "VALUES('inc-fractional-text-version','target-text-version','1.5',1,'Detected','DatabaseCheckFailed',0)"
        ),
        "text-coerced fractional record_version accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO incidents(incident_id,target_key,record_version,incident_revision,status,kind,detected_at_ms) "
            "VALUES('inc-fractional-revision','target-revision',1,1.5,'Detected','DatabaseCheckFailed',0)"
        ),
        "fractional incident_revision accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO incidents(incident_id,target_key,record_version,incident_revision,status,kind,detected_at_ms) "
            "VALUES('inc-fractional-time','target-time',1,1,'Detected','DatabaseCheckFailed',1.5)"
        ),
        "fractional timestamp accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO evidence VALUES('inc-synthetic','ev-fractional-ordinal',0.5,100,'Process','{}')"
        ),
        "fractional ordinal accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO evidence VALUES('inc-synthetic','ev-fractional-text-ordinal','0.5',100,'Process','{}')"
        ),
        "text-coerced fractional ordinal accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO evidence VALUES('inc-synthetic','ev-fractional-time',4,100.5,'Process','{}')"
        ),
        "fractional evidence timestamp accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO evidence VALUES('inc-synthetic','ev-fractional-text-time',5,'100.5','Process','{}')"
        ),
        "text-coerced fractional timestamp accepted",
    )
    require(
        connection.execute(
            "SELECT typeof(ordinal), typeof(observed_at_ms) FROM evidence WHERE evidence_id='ev-min-time'"
        ).fetchone() == ("integer", "integer"),
        "signed boundary values were not stored as SQLite INTEGER",
    )
    require(
        connection.execute("SELECT evidence_id FROM evidence WHERE incident_id=? AND ordinal=?", ("inc-synthetic", int64_max)).fetchone()
        == ("ev-min-time",),
        "INT64_MAX ordinal did not round-trip",
    )
    connection.execute(
        "INSERT INTO evidence VALUES('inc-synthetic','9223372036854775807',6,0,'Process','{}')"
    )
    require(
        connection.execute("SELECT typeof(evidence_id) FROM evidence WHERE evidence_id='9223372036854775807'").fetchone()
        == ("text",),
        "numeric-looking identifier was not retained as TEXT",
    )
    connection.rollback()
    connection.close()


def test_ordinal_constraints(directory: pathlib.Path) -> None:
    connection = initialize_fresh(directory / "ordinals.sqlite")
    insert_incident(connection)
    connection.execute(
        "INSERT INTO evidence VALUES('inc-synthetic','ev-a',0,100,'Process','{}')"
    )
    expect_integrity_error(
        lambda: connection.execute("INSERT INTO evidence VALUES('inc-synthetic','ev-b',0,101,'Http','{}')"),
        "duplicate evidence ordinal accepted",
    )
    expect_integrity_error(
        lambda: connection.execute("INSERT INTO evidence VALUES('inc-synthetic','ev-negative',-1,102,'Http','{}')"),
        "negative evidence ordinal accepted",
    )
    connection.execute(
        "INSERT INTO plans VALUES('inc-synthetic','plan-a',1,0,'StartStoppedOwnedTarget','{}',1,2,'synthetic')"
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO plans VALUES('inc-synthetic','plan-b',1,0,'ForceStopOwnedTarget','{}',1,2,'synthetic')"
        ),
        "duplicate plan ordinal accepted",
    )
    connection.execute("INSERT INTO evidence VALUES('inc-synthetic','ev-b',1,101,'Http','{}')")
    connection.execute(
        "INSERT INTO plan_evidence VALUES('inc-synthetic','plan-a',1,'ev-a',0)"
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO plan_evidence VALUES('inc-synthetic','plan-a',1,'ev-b',0)"
        ),
        "duplicate plan_evidence ordinal accepted",
    )
    connection.rollback()
    connection.close()


def seed_ordered_fixture(connection: sqlite3.Connection) -> None:
    insert_incident(connection)
    for ordinal, evidence_id in ((2, "ev-z"), (0, "ev-a"), (1, "ev-m")):
        connection.execute(
            "INSERT INTO evidence VALUES(?,?,?,?,?,?)",
            ("inc-synthetic", evidence_id, ordinal, 100 + ordinal, "Process", "{}"),
        )
    for ordinal, plan_id in ((1, "plan-z"), (0, "plan-a")):
        connection.execute(
            "INSERT INTO plans VALUES(?,?,?,?,?,?,?,?,?)",
            ("inc-synthetic", plan_id, 1, ordinal, "StartStoppedOwnedTarget", "{}", 10, 20, "synthetic"),
        )
    for ordinal, evidence_id in ((1, "ev-z"), (0, "ev-a")):
        connection.execute(
            "INSERT INTO plan_evidence VALUES(?,?,?,?,?)",
            ("inc-synthetic", "plan-a", 1, evidence_id, ordinal),
        )
    for ordinal, audit_id in ((1, "audit-z"), (0, "audit-a")):
        connection.execute(
            "INSERT INTO rule_audits VALUES(?,?,?,?,?,?,?)",
            (audit_id, "inc-synthetic", ordinal, "rules-v1", None, 200 + ordinal, "{}"),
        )
    connection.execute(
        "INSERT INTO rule_audit_evidence_refs VALUES('inc-synthetic','audit-a',1,'ev-z')"
    )
    connection.execute(
        "INSERT INTO rule_audit_evidence_refs VALUES('inc-synthetic','audit-a',0,'ev-a')"
    )
    connection.execute(
        "INSERT INTO approvals VALUES('approval-a','inc-synthetic','plan-a',1,1,1,'Approve',300,'synthetic')"
    )
    connection.execute(
        "INSERT INTO attempts VALUES('attempt-a','inc-synthetic','plan-a',1,'approval-a',0,'Prepared',400,NULL)"
    )
    # A second valid plan and approval supply the second attempt's required composite FK.
    connection.execute(
        "INSERT INTO plans VALUES('inc-synthetic','plan-b',1,2,'ForceStopOwnedTarget','{}',10,20,'synthetic')"
    )
    connection.execute(
        "INSERT INTO approvals VALUES('approval-z','inc-synthetic','plan-b',1,1,2,'Approve',301,'synthetic')"
    )
    connection.execute(
        "INSERT INTO attempts VALUES('attempt-z','inc-synthetic','plan-b',1,'approval-z',1,'Prepared',401,NULL)"
    )
    connection.execute(
        "INSERT INTO execution_observations VALUES('inc-synthetic','attempt-a',0,'KnownFailure',NULL,NULL,500)"
    )
    for ordinal, verification_id, attempt_id in ((1, "verify-z", "attempt-z"), (0, "verify-a", "attempt-a")):
        connection.execute(
            "INSERT INTO verification_batches VALUES(?,?,?,?,?,?,?,?,?)",
            (verification_id, "inc-synthetic", attempt_id, ordinal, 600 + ordinal, "Passed", "NotRun", "NotRun", "{}"),
        )
    connection.execute(
        "INSERT INTO verification_evidence VALUES('verify-a',1,'inc-synthetic','ev-z')"
    )
    connection.execute(
        "INSERT INTO verification_evidence VALUES('verify-a',0,'inc-synthetic','ev-a')"
    )
    for ordinal, event_id in ((1, "event-z"), (0, "event-a")):
        connection.execute(
            "INSERT INTO accepted_events VALUES(?,?,?,?,?)",
            (event_id, "inc-synthetic", ordinal, "synthetic-hash", 700 + ordinal),
        )


def test_nested_and_collection_ordinal_conflicts(directory: pathlib.Path) -> None:
    connection = initialize_fresh(directory / "nested-ordinals.sqlite")
    seed_ordered_fixture(connection)
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO rule_audit_evidence_refs VALUES('inc-synthetic','audit-a',0,'ev-m')"
        ),
        "duplicate RuleAudit.evidenceRefs ordinal accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO verification_evidence VALUES('verify-a',0,'inc-synthetic','ev-m')"
        ),
        "duplicate VerificationBatch.evidence ordinal accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO approvals VALUES('approval-c','inc-synthetic','plan-a',1,1,1,'Approve',302,'synthetic')"
        ),
        "duplicate approval ordinal accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO rule_audits VALUES('audit-c','inc-synthetic',0,'rules-v1',NULL,300,'{}')"
        ),
        "duplicate rule_audit ordinal accepted",
    )
    connection.execute(
        "INSERT INTO plans VALUES('inc-synthetic','plan-c',1,3,'ForceStopOwnedTarget','{}',1,2,'synthetic')"
    )
    connection.execute(
        "INSERT INTO approvals VALUES('approval-c','inc-synthetic','plan-c',1,1,3,'Approve',303,'synthetic')"
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO attempts VALUES('attempt-c','inc-synthetic','plan-c',1,'approval-c',0,'Prepared',404,NULL)"
        ),
        "duplicate attempt ordinal accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO execution_observations VALUES('inc-synthetic','attempt-z',0,'KnownFailure',NULL,NULL,501)"
        ),
        "duplicate execution ordinal accepted",
    )
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO verification_batches VALUES('verify-c','inc-synthetic','attempt-a',0,603,'Passed','NotRun','NotRun','{}')"
        ),
        "duplicate verification ordinal accepted",
    )
    expect_integrity_error(
        lambda: connection.execute("INSERT INTO accepted_events VALUES('event-c','inc-synthetic',0,'hash',703)"),
        "duplicate accepted-event ordinal accepted",
    )
    connection.rollback()
    connection.close()


def test_reopen_ordering(directory: pathlib.Path) -> None:
    path = directory / "ordered.sqlite"
    connection = initialize_fresh(path)
    seed_ordered_fixture(connection)
    connection.commit()
    connection.close()

    reopened = sqlite3.connect(path)
    reopened.execute("PRAGMA foreign_keys = ON")
    require(reopened.execute("PRAGMA foreign_keys").fetchone()[0] == 1, "FK pragma not enabled after reopen")
    checks = (
        ("SELECT evidence_id FROM evidence WHERE incident_id=? ORDER BY ordinal", ("inc-synthetic",), ["ev-a", "ev-m", "ev-z"]),
        ("SELECT plan_id FROM plans WHERE incident_id=? ORDER BY ordinal", ("inc-synthetic",), ["plan-a", "plan-z", "plan-b"]),
        ("SELECT approval_id FROM approvals WHERE incident_id=? ORDER BY ordinal", ("inc-synthetic",), ["approval-a", "approval-z"]),
        ("SELECT evidence_id FROM plan_evidence WHERE incident_id=? AND plan_id=? ORDER BY ordinal", ("inc-synthetic", "plan-a"), ["ev-a", "ev-z"]),
        ("SELECT audit_id FROM rule_audits WHERE incident_id=? ORDER BY ordinal", ("inc-synthetic",), ["audit-a", "audit-z"]),
        ("SELECT evidence_id FROM rule_audit_evidence_refs WHERE audit_id=? ORDER BY ordinal", ("audit-a",), ["ev-a", "ev-z"]),
        ("SELECT attempt_id FROM attempts WHERE incident_id=? ORDER BY ordinal", ("inc-synthetic",), ["attempt-a", "attempt-z"]),
        ("SELECT attempt_id FROM execution_observations WHERE incident_id=? ORDER BY ordinal", ("inc-synthetic",), ["attempt-a"]),
        ("SELECT verification_id FROM verification_batches WHERE incident_id=? ORDER BY ordinal", ("inc-synthetic",), ["verify-a", "verify-z"]),
        ("SELECT evidence_id FROM verification_evidence WHERE verification_id=? ORDER BY ordinal", ("verify-a",), ["ev-a", "ev-z"]),
        ("SELECT event_id FROM accepted_events WHERE incident_id=? ORDER BY ordinal", ("inc-synthetic",), ["event-a", "event-z"]),
    )
    for query, params, expected in checks:
        actual = [row[0] for row in reopened.execute(query, params)]
        require(actual == expected, f"ordered reopen mismatch for {query}: {actual}")
    require(reopened.execute("PRAGMA foreign_key_check").fetchall() == [], "synthetic fixture has FK violations")
    reopened.close()


def test_version_upper_bound_and_atomic_rejection(directory: pathlib.Path) -> None:
    connection = initialize_fresh(directory / "version-bound.sqlite")
    seed_ordered_fixture(connection)
    int64_max = 9_223_372_036_854_775_807
    connection.execute("UPDATE incidents SET record_version=? WHERE incident_id='inc-synthetic'", (int64_max - 1,))
    connection.execute(
        "INSERT INTO record_history VALUES('inc-synthetic',?,?,?)",
        (int64_max - 1, 1000, '{"recordVersion":9223372036854775806}'),
    )
    connection.execute(
        "INSERT INTO prepared_attempt_terminations VALUES(?,?,?,?,?,?)",
        ("attempt-a", "inc-synthetic", 0, 500, int64_max - 1, "PlanCancelled"),
    )
    require(
        connection.execute("SELECT record_version FROM incidents WHERE incident_id='inc-synthetic'").fetchone()
        == (int64_max,),
        "INT64_MAX-1 did not increment to INT64_MAX",
    )
    connection.execute(
        "INSERT INTO record_history VALUES('inc-synthetic',?,?,?)",
        (int64_max, 1001, '{"recordVersion":9223372036854775807}'),
    )
    before = database_snapshot(connection)
    expect_integrity_error(
        lambda: connection.execute(
            "INSERT INTO prepared_attempt_terminations VALUES(?,?,?,?,?,?)",
            ("attempt-z", "inc-synthetic", 1, 501, int64_max, "PlanExpired"),
        ),
        "recordVersion overflow beyond INT64_MAX was accepted",
    )
    require(database_snapshot(connection) == before, "overflow rejection modified version, related rows or history")
    connection.rollback()
    connection.close()


def test_history_guards(directory: pathlib.Path) -> None:
    connection = initialize_fresh(directory / "history.sqlite")
    insert_incident(connection)
    connection.execute("INSERT INTO record_history VALUES('inc-synthetic',1,1000,'{}')")
    connection.commit()
    expect_integrity_error(
        lambda: connection.execute("UPDATE record_history SET canonical_record_json='{}' WHERE incident_id='inc-synthetic'"),
        "history update guard did not fire",
    )
    expect_integrity_error(
        lambda: connection.execute("DELETE FROM record_history WHERE incident_id='inc-synthetic'"),
        "history delete guard did not fire",
    )
    expect_integrity_error(
        lambda: connection.execute("INSERT INTO record_history VALUES('inc-synthetic',1,1001,'{}')"),
        "duplicate history version accepted",
    )
    expect_integrity_error(
        lambda: connection.execute("INSERT INTO record_history VALUES('inc-synthetic',2,1002,'{}')"),
        "history row with a non-current incident version accepted",
    )
    connection.rollback()
    connection.close()


def run() -> int:
    tests: tuple[tuple[str, Callable[[pathlib.Path], None]], ...] = (
        ("S01 fresh initialization", test_fresh_initialization),
        ("S02 rejected initialization preserves state", test_initialization_refusal),
        ("S03 constraints and guards", test_constraints_and_guards),
        ("S04 integer storage types and boundaries", test_integer_storage_and_boundaries),
        ("S05 ordinal constraints", test_ordinal_constraints),
        ("S06 nested and collection ordinal conflicts", test_nested_and_collection_ordinal_conflicts),
        ("S07 close/reopen ordering", test_reopen_ordering),
        ("S08 recordVersion upper bound and overflow rejection", test_version_upper_bound_and_atomic_rejection),
        ("S09 immutable history guards", test_history_guards),
    )
    passed = 0
    failed = 0
    with tempfile.TemporaryDirectory(prefix="rs24-incident-schema-v1-") as temporary:
        directory = pathlib.Path(temporary)
        for name, test in tests:
            try:
                test(directory)
            except Exception as error:  # each test is reported explicitly before returning failure
                failed += 1
                print(f"FAIL {name}: {error}", file=sys.stderr)
            else:
                passed += 1
                print(f"PASS {name}")
    print(f"Python {sys.version.split()[0]}; SQLite {sqlite3.sqlite_version}")
    print(f"Result: {passed} passed, {failed} failed, {len(tests)} total")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(run())
