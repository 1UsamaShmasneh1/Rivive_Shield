-- RS-24 Incident SQLite schema v1 REVIEW PROPOSAL ONLY; NOT APPROVED.
-- Source basis: candidate incident_proposed.sql, identical Git blob at
-- 2f9267f23a058f3a6f6cdd29d240e6adf65129da and 64de5872cf3b97319e60c0d2f0c08e20ac8f2990.
-- This is not a production initializer and does not authorize dispatch or Incident persistence.
-- Run only against a brand-new file created exclusively by the caller. The caller must
-- preflight user_version=0, no user objects/data, and foreign_keys=ON before running this file.
-- This TEMP preflight trigger independently rejects a nonzero main.user_version or any main
-- schema object before persistent DDL. TEMP objects disappear with the connection.
-- CREATE collisions fail; there is no DROP/REPLACE or IF NOT EXISTS migration behavior.
PRAGMA foreign_keys = ON;
CREATE TEMP TABLE rs24_v1_init_guard (guard_value INTEGER NOT NULL);
CREATE TEMP TRIGGER rs24_v1_init_guard_check
BEFORE INSERT ON rs24_v1_init_guard
WHEN (SELECT user_version FROM pragma_user_version) <> 0
  OR EXISTS (
	SELECT 1 FROM main.sqlite_master
	WHERE type IN ('table', 'view', 'index', 'trigger')
	  AND name NOT LIKE 'sqlite_%'
  )
BEGIN
	SELECT RAISE(ABORT, 'incident_schema_requires_new_empty_database_user_version_zero');
END;
INSERT INTO rs24_v1_init_guard(guard_value) VALUES (1);
DROP TRIGGER rs24_v1_init_guard_check;
DROP TABLE rs24_v1_init_guard;
PRAGMA journal_mode = WAL;
PRAGMA synchronous = FULL;
BEGIN IMMEDIATE;

CREATE TABLE incident_schema_version (
	singleton INTEGER PRIMARY KEY CHECK (typeof(singleton) = 'integer' AND singleton = 1),
	version INTEGER NOT NULL CHECK (typeof(version) = 'integer' AND version = 1)
);

CREATE TABLE incidents (
	incident_id TEXT PRIMARY KEY NOT NULL CHECK (typeof(incident_id) = 'text'),
	target_key TEXT NOT NULL CHECK (typeof(target_key) = 'text'),
	record_version INTEGER NOT NULL CHECK (typeof(record_version) = 'integer' AND record_version > 0 AND record_version <= 9223372036854775807),
	incident_revision INTEGER NOT NULL CHECK (typeof(incident_revision) = 'integer' AND incident_revision > 0 AND incident_revision <= 9223372036854775807),
	status TEXT NOT NULL CHECK (status IN (
		'Detected', 'Diagnosing', 'AwaitingApproval', 'Executing', 'Verifying',
		'Recovered', 'Declined', 'Unresolved', 'NeedsReview'
	)),
	kind TEXT NOT NULL,
	detected_at_ms INTEGER NOT NULL CHECK (typeof(detected_at_ms) = 'integer'),
	closed_at_ms INTEGER CHECK (closed_at_ms IS NULL OR typeof(closed_at_ms) = 'integer'),
	unresolved_effects INTEGER NOT NULL DEFAULT 0 CHECK (typeof(unresolved_effects) = 'integer' AND unresolved_effects IN (0, 1)),
	CHECK (
		closed_at_ms IS NULL OR
		(status IN ('Recovered', 'Declined', 'Unresolved') AND unresolved_effects = 0)
	)
);
CREATE UNIQUE INDEX one_open_incident_per_target
	ON incidents(target_key) WHERE closed_at_ms IS NULL;

CREATE TABLE evidence (
	incident_id TEXT NOT NULL REFERENCES incidents(incident_id),
	evidence_id TEXT NOT NULL CHECK (typeof(evidence_id) = 'text'),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	observed_at_ms INTEGER NOT NULL CHECK (typeof(observed_at_ms) = 'integer'),
	kind TEXT NOT NULL,
	metadata_json TEXT NOT NULL,
	PRIMARY KEY (incident_id, evidence_id),
	UNIQUE (incident_id, ordinal)
);

CREATE TABLE plans (
	incident_id TEXT NOT NULL REFERENCES incidents(incident_id),
	plan_id TEXT NOT NULL,
	plan_revision INTEGER NOT NULL CHECK (typeof(plan_revision) = 'integer' AND plan_revision > 0 AND plan_revision <= 9223372036854775807),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	action TEXT NOT NULL CHECK (action IN ('StartStoppedOwnedTarget', 'ForceStopOwnedTarget')),
	target_identity_json TEXT NOT NULL,
	created_at_ms INTEGER NOT NULL CHECK (typeof(created_at_ms) = 'integer'),
	expires_at_ms INTEGER NOT NULL CHECK (typeof(expires_at_ms) = 'integer' AND expires_at_ms > created_at_ms),
	explanation TEXT NOT NULL,
	PRIMARY KEY (incident_id, plan_id, plan_revision),
	UNIQUE (incident_id, ordinal)
);

CREATE TABLE plan_evidence (
	incident_id TEXT NOT NULL,
	plan_id TEXT NOT NULL,
	plan_revision INTEGER NOT NULL CHECK (typeof(plan_revision) = 'integer' AND plan_revision > 0 AND plan_revision <= 9223372036854775807),
	evidence_id TEXT NOT NULL CHECK (typeof(evidence_id) = 'text'),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	PRIMARY KEY (incident_id, plan_id, plan_revision, evidence_id),
	UNIQUE (incident_id, plan_id, plan_revision, ordinal),
	FOREIGN KEY (incident_id, plan_id, plan_revision)
		REFERENCES plans(incident_id, plan_id, plan_revision),
	FOREIGN KEY (incident_id, evidence_id)
		REFERENCES evidence(incident_id, evidence_id)
);

CREATE TABLE approvals (
	approval_id TEXT PRIMARY KEY NOT NULL CHECK (typeof(approval_id) = 'text'),
	incident_id TEXT NOT NULL CHECK (typeof(incident_id) = 'text'),
	plan_id TEXT NOT NULL CHECK (typeof(plan_id) = 'text'),
	plan_revision INTEGER NOT NULL CHECK (typeof(plan_revision) = 'integer' AND plan_revision > 0 AND plan_revision <= 9223372036854775807),
	incident_revision INTEGER NOT NULL CHECK (typeof(incident_revision) = 'integer' AND incident_revision > 0 AND incident_revision <= 9223372036854775807),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	decision TEXT NOT NULL CHECK (decision IN ('Approve', 'Reject')),
	decided_at_ms INTEGER NOT NULL CHECK (typeof(decided_at_ms) = 'integer'),
	operator_label TEXT NOT NULL CHECK (typeof(operator_label) = 'text'),
	UNIQUE (incident_id, plan_id, plan_revision, approval_id),
	UNIQUE (incident_id, ordinal),
	FOREIGN KEY (incident_id, plan_id, plan_revision)
		REFERENCES plans(incident_id, plan_id, plan_revision)
);

CREATE TABLE attempts (
	attempt_id TEXT PRIMARY KEY NOT NULL CHECK (typeof(attempt_id) = 'text'),
	incident_id TEXT NOT NULL CHECK (typeof(incident_id) = 'text'),
	plan_id TEXT NOT NULL CHECK (typeof(plan_id) = 'text'),
	plan_revision INTEGER NOT NULL CHECK (typeof(plan_revision) = 'integer' AND plan_revision > 0 AND plan_revision <= 9223372036854775807),
	approval_id TEXT NOT NULL UNIQUE CHECK (typeof(approval_id) = 'text'),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	status TEXT NOT NULL CHECK (status IN ('Prepared', 'Dispatching', 'Succeeded', 'Failed', 'Uncertain')),
	prepared_at_ms INTEGER NOT NULL CHECK (typeof(prepared_at_ms) = 'integer'),
	dispatch_claimed_at_ms INTEGER CHECK (dispatch_claimed_at_ms IS NULL OR typeof(dispatch_claimed_at_ms) = 'integer'),
	UNIQUE (incident_id, attempt_id),
	UNIQUE (incident_id, ordinal),
	UNIQUE (incident_id, plan_id, plan_revision),
	FOREIGN KEY (incident_id, plan_id, plan_revision, approval_id)
		REFERENCES approvals(incident_id, plan_id, plan_revision, approval_id),
	CHECK (
		(status = 'Prepared' AND dispatch_claimed_at_ms IS NULL) OR
		(status <> 'Prepared' AND dispatch_claimed_at_ms IS NOT NULL)
	)
);

CREATE TABLE dispatch_claims (
	attempt_id TEXT PRIMARY KEY NOT NULL CHECK (typeof(attempt_id) = 'text') REFERENCES attempts(attempt_id),
	incident_id TEXT NOT NULL CHECK (typeof(incident_id) = 'text'),
	expected_record_version INTEGER NOT NULL CHECK (typeof(expected_record_version) = 'integer' AND expected_record_version > 0 AND expected_record_version <= 9223372036854775807),
	claimed_at_ms INTEGER NOT NULL CHECK (typeof(claimed_at_ms) = 'integer'),
	FOREIGN KEY (incident_id, attempt_id) REFERENCES attempts(incident_id, attempt_id)
);

CREATE TRIGGER validate_dispatch_claim
BEFORE INSERT ON dispatch_claims
WHEN NOT EXISTS (
	SELECT 1
	FROM attempts AS a
	JOIN incidents AS i ON i.incident_id = a.incident_id
	WHERE a.attempt_id = NEW.attempt_id
	  AND a.incident_id = NEW.incident_id
	  AND a.status = 'Prepared'
	  AND a.dispatch_claimed_at_ms IS NULL
	  AND i.status = 'AwaitingApproval'
	  AND i.closed_at_ms IS NULL
	  AND i.record_version = NEW.expected_record_version
	  AND NOT EXISTS (SELECT 1 FROM prepared_attempt_terminations AS t WHERE t.attempt_id = a.attempt_id)
	  AND NOT EXISTS (SELECT 1 FROM dispatch_claims AS c WHERE c.attempt_id = a.attempt_id)
)
BEGIN
	SELECT RAISE(ABORT, 'dispatch_claim_requires_current_unclaimed_prepared_attempt');
END;

CREATE TABLE prepared_attempt_terminations (
	attempt_id TEXT PRIMARY KEY NOT NULL CHECK (typeof(attempt_id) = 'text'),
	incident_id TEXT NOT NULL CHECK (typeof(incident_id) = 'text'),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	terminated_at_ms INTEGER NOT NULL CHECK (typeof(terminated_at_ms) = 'integer'),
	expected_record_version INTEGER NOT NULL CHECK (typeof(expected_record_version) = 'integer' AND expected_record_version > 0 AND expected_record_version <= 9223372036854775807),
	reason_code TEXT NOT NULL CHECK (reason_code IN (
		'PlanCancelled', 'PlanInvalidated', 'PlanExpired', 'ControllerRestart'
	)),
	UNIQUE (incident_id, ordinal),
	FOREIGN KEY (incident_id, attempt_id) REFERENCES attempts(incident_id, attempt_id)
);
CREATE TRIGGER validate_prepared_attempt_termination
BEFORE INSERT ON prepared_attempt_terminations
WHEN NOT EXISTS (
	SELECT 1
	FROM attempts AS a
	JOIN incidents AS i ON i.incident_id = a.incident_id
	WHERE a.attempt_id = NEW.attempt_id
	  AND a.incident_id = NEW.incident_id
	  AND a.status = 'Prepared'
	  AND a.dispatch_claimed_at_ms IS NULL
	  AND i.closed_at_ms IS NULL
	  AND i.record_version = NEW.expected_record_version
	  AND NEW.terminated_at_ms >= a.prepared_at_ms
	  AND i.record_version < 9223372036854775807
	  AND NOT EXISTS (SELECT 1 FROM dispatch_claims AS c WHERE c.attempt_id = a.attempt_id)
	  AND NOT EXISTS (SELECT 1 FROM prepared_attempt_terminations AS t WHERE t.attempt_id = a.attempt_id)
)
BEGIN
	SELECT RAISE(ABORT, 'termination_requires_unclaimed_prepared_attempt');
END;
CREATE TRIGGER apply_prepared_attempt_termination
AFTER INSERT ON prepared_attempt_terminations
BEGIN
	UPDATE incidents
	   SET record_version = record_version + 1
	 WHERE incident_id = NEW.incident_id;
END;
CREATE TRIGGER immutable_termination_update
BEFORE UPDATE ON prepared_attempt_terminations
BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_termination_delete
BEFORE DELETE ON prepared_attempt_terminations
BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;

CREATE TABLE execution_observations (
	incident_id TEXT NOT NULL,
	attempt_id TEXT NOT NULL,
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	outcome TEXT NOT NULL CHECK (outcome IN ('Applied', 'KnownFailure', 'Uncertain')),
	resulting_process_json TEXT,
	failure_json TEXT,
	finished_at_ms INTEGER NOT NULL CHECK (typeof(finished_at_ms) = 'integer'),
	PRIMARY KEY (incident_id, attempt_id),
	UNIQUE (incident_id, ordinal),
	FOREIGN KEY (incident_id, attempt_id) REFERENCES attempts(incident_id, attempt_id)
);

CREATE TABLE verification_batches (
	verification_id TEXT PRIMARY KEY NOT NULL CHECK (typeof(verification_id) = 'text'),
	incident_id TEXT NOT NULL CHECK (typeof(incident_id) = 'text'),
	attempt_id TEXT NOT NULL CHECK (typeof(attempt_id) = 'text'),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	checked_at_ms INTEGER NOT NULL CHECK (typeof(checked_at_ms) = 'integer'),
	process_check TEXT NOT NULL CHECK (process_check IN ('Passed', 'Failed', 'Inconclusive', 'NotRun')),
	database_check TEXT NOT NULL CHECK (database_check IN ('Passed', 'Failed', 'Inconclusive', 'NotRun')),
	functional_check TEXT NOT NULL CHECK (functional_check IN ('Passed', 'Failed', 'Inconclusive', 'NotRun')),
	metadata_json TEXT NOT NULL,
	UNIQUE (incident_id, ordinal),
	UNIQUE (incident_id, verification_id),
	FOREIGN KEY (incident_id, attempt_id) REFERENCES attempts(incident_id, attempt_id)
);

CREATE TABLE rule_audits (
	audit_id TEXT PRIMARY KEY NOT NULL CHECK (typeof(audit_id) = 'text'),
	incident_id TEXT NOT NULL CHECK (typeof(incident_id) = 'text') REFERENCES incidents(incident_id),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	ruleset_version TEXT NOT NULL CHECK (typeof(ruleset_version) = 'text'),
	matched_rule_id TEXT CHECK (matched_rule_id IS NULL OR typeof(matched_rule_id) = 'text'),
	evaluated_at_ms INTEGER NOT NULL CHECK (typeof(evaluated_at_ms) = 'integer'),
	metadata_json TEXT NOT NULL CHECK (typeof(metadata_json) = 'text'),
	UNIQUE (incident_id, ordinal),
	UNIQUE (incident_id, audit_id)
);
CREATE TABLE rule_audit_evidence_refs (
	incident_id TEXT NOT NULL CHECK (typeof(incident_id) = 'text'),
	audit_id TEXT NOT NULL CHECK (typeof(audit_id) = 'text'),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	evidence_id TEXT NOT NULL CHECK (typeof(evidence_id) = 'text'),
	PRIMARY KEY (audit_id, ordinal),
	FOREIGN KEY (incident_id, audit_id) REFERENCES rule_audits(incident_id, audit_id),
	FOREIGN KEY (incident_id, evidence_id) REFERENCES evidence(incident_id, evidence_id)
);

CREATE TABLE verification_evidence (
	verification_id TEXT NOT NULL CHECK (typeof(verification_id) = 'text'),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	incident_id TEXT NOT NULL CHECK (typeof(incident_id) = 'text'),
	evidence_id TEXT NOT NULL CHECK (typeof(evidence_id) = 'text'),
	PRIMARY KEY (verification_id, ordinal),
	FOREIGN KEY (incident_id, verification_id)
		REFERENCES verification_batches(incident_id, verification_id),
	FOREIGN KEY (incident_id, evidence_id) REFERENCES evidence(incident_id, evidence_id)
);

CREATE TABLE accepted_events (
	event_id TEXT PRIMARY KEY NOT NULL CHECK (typeof(event_id) = 'text'),
	incident_id TEXT NOT NULL CHECK (typeof(incident_id) = 'text') REFERENCES incidents(incident_id),
	ordinal INTEGER NOT NULL CHECK (typeof(ordinal) = 'integer' AND ordinal >= 0),
	canonical_payload_hash TEXT NOT NULL CHECK (typeof(canonical_payload_hash) = 'text'),
	accepted_at_ms INTEGER NOT NULL CHECK (typeof(accepted_at_ms) = 'integer'),
	UNIQUE (incident_id, ordinal)
);

CREATE TABLE record_history (
	incident_id TEXT NOT NULL CHECK (typeof(incident_id) = 'text') REFERENCES incidents(incident_id),
	record_version INTEGER NOT NULL CHECK (typeof(record_version) = 'integer' AND record_version > 0 AND record_version <= 9223372036854775807),
	committed_at_ms INTEGER NOT NULL CHECK (typeof(committed_at_ms) = 'integer'),
	canonical_record_json TEXT NOT NULL CHECK (typeof(canonical_record_json) = 'text'),
	PRIMARY KEY (incident_id, record_version)
);
CREATE TRIGGER validate_history_version_key
BEFORE INSERT ON record_history
WHEN NOT EXISTS (
	SELECT 1 FROM incidents
	WHERE incident_id = NEW.incident_id AND record_version = NEW.record_version
)
BEGIN SELECT RAISE(ABORT, 'history_version_must_match_incident'); END;
CREATE TRIGGER immutable_record_history_update
BEFORE UPDATE ON record_history
BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_record_history_delete
BEFORE DELETE ON record_history
BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER no_delete_incidents
BEFORE DELETE ON incidents
BEGIN SELECT RAISE(ABORT, 'preserve_history'); END;
CREATE TRIGGER no_delete_attempts
BEFORE DELETE ON attempts
BEGIN SELECT RAISE(ABORT, 'preserve_history'); END;
CREATE TRIGGER immutable_evidence_update BEFORE UPDATE ON evidence BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_evidence_delete BEFORE DELETE ON evidence BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_plans_update BEFORE UPDATE ON plans BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_plans_delete BEFORE DELETE ON plans BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_plan_evidence_update BEFORE UPDATE ON plan_evidence BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_plan_evidence_delete BEFORE DELETE ON plan_evidence BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_approvals_update BEFORE UPDATE ON approvals BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_approvals_delete BEFORE DELETE ON approvals BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_dispatch_claim_update BEFORE UPDATE ON dispatch_claims BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_dispatch_claim_delete BEFORE DELETE ON dispatch_claims BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_execution_update BEFORE UPDATE ON execution_observations BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_execution_delete BEFORE DELETE ON execution_observations BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_verification_update BEFORE UPDATE ON verification_batches BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_verification_delete BEFORE DELETE ON verification_batches BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_rule_audit_update BEFORE UPDATE ON rule_audits BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_rule_audit_delete BEFORE DELETE ON rule_audits BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_accepted_event_update BEFORE UPDATE ON accepted_events BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER immutable_accepted_event_delete BEFORE DELETE ON accepted_events BEGIN SELECT RAISE(ABORT, 'immutable_history'); END;
CREATE TRIGGER incident_no_identity_change
BEFORE UPDATE ON incidents
WHEN NEW.incident_id <> OLD.incident_id
  OR NEW.target_key <> OLD.target_key
  OR OLD.closed_at_ms IS NOT NULL
BEGIN
	SELECT RAISE(ABORT, 'closed_or_identity_changed');
END;

INSERT INTO incident_schema_version(singleton, version) VALUES (1, 1);
PRAGMA user_version = 1;
COMMIT;
