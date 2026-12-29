#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <sqlite3.h>
#include "IncidentJsonCodecInternal.h"
#include "Schema.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <memory>
#include <stdexcept>

namespace rivive::p3_draft {
namespace {
namespace codec = rivive::rs24::incident_codec_detail;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
using S = IncidentStatus;
using A = AttemptStatus;
UtcTime utc() { return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now()); }

void require(bool ok, const char* msg) {
    if (!ok) throw Error{ErrorCode::Conflict, msg};
}
void sqlCheck(int rc) {
    if (rc == SQLITE_OK) return;
    if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) throw Error{ErrorCode::Busy, "Incident store busy"};
    if (rc == SQLITE_CONSTRAINT) throw Error{ErrorCode::Conflict, "Incident integrity constraint"};
    throw Error{ErrorCode::StorageUnavailable, "SQLite incident operation failed (" + std::to_string(rc) + ")"};
}
void bindValue(sqlite3_stmt* st, int pos, const std::string& s) {
    require(s.size() <= codec::kMaxRecordBytes && s.find('\0') == std::string::npos, "Invalid text");
    sqlCheck(sqlite3_bind_text(st, pos, s.data(), static_cast<int>(s.size()), SQLITE_TRANSIENT));
}
void bindValue(sqlite3_stmt* st, int pos, UtcTime t) {
    sqlCheck(sqlite3_bind_int64(st, pos, t.time_since_epoch().count()));
}
void bindValue(sqlite3_stmt* st, int pos, Version v) {
    require(v <= static_cast<Version>(std::numeric_limits<sqlite3_int64>::max()), "SQLite integer overflow");
    sqlCheck(sqlite3_bind_int64(st, pos, static_cast<sqlite3_int64>(v)));
}
template<class... Args>
Statement statement(sqlite3* db, const char* sql, const Args&... args) {
    sqlite3_stmt* raw = nullptr;
    sqlCheck(sqlite3_prepare_v2(db, sql, -1, &raw, nullptr));
    Statement result(raw, sqlite3_finalize);
    if constexpr (sizeof...(Args) != 0) {
        int n = 0;
        (bindValue(raw, ++n, args), ...);
    }
    return result;
}
bool row(sqlite3_stmt* st) {
    const int r = sqlite3_step(st);
    if (r == SQLITE_ROW) return true;
    if (r != SQLITE_DONE) sqlCheck(r);
    return false;
}
template<class... Args>
void writeSql(sqlite3* db, const char* sql, const Args&... args) {
    const auto stmt = statement(db, sql, args...);
    require(!row(stmt.get()), "Unexpected SQLite result");
}
std::string column(sqlite3_stmt* stmt, int index) {
    const auto size = sqlite3_column_bytes(stmt, index);
    const auto* text = sqlite3_column_text(stmt, index);
    require(text && size > 0 && size <= static_cast<int>(codec::kMaxRecordBytes), "Invalid SQLite text");
    return {reinterpret_cast<const char*>(text), static_cast<std::size_t>(size)};
}
template<typename T, class F>
Result<T> transaction(sqlite3* db, bool write, F body) {
    if (!db) return Error{ErrorCode::StorageUnavailable, "Incident store is not open"};
    bool committing = false;
    try {
        writeSql(db, write ? "BEGIN IMMEDIATE" : "BEGIN");
        T value = body();
        committing = true;
        writeSql(db, "COMMIT");
        return value;
    } catch (const Error& e) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        if (committing && write) return Error{ErrorCode::OutcomeUncertain, "Unconfirmed SQLite commit"};
        return e;
    } catch (...) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        return Error{ErrorCode::StorageUnavailable, "Cannot validate incident storage or codec"};
    }
}
std::string hashRecord(const std::string& encoded) {
    // Local commitment to the accepted record only. The P3 save signature does
    // not include the original envelope. Never infer replay authority from it.
    BYTE digest[32]{};
    require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<char*>(encoded.data())), static_cast<ULONG>(encoded.size()),
        digest, sizeof(digest)) == 0, "Digest failed");
    const char* hex = "0123456789abcdef";
    std::string out = "record-sha256:";
    for (auto b : digest) {out += hex[b >> 4]; out += hex[b & 15];}
    return out;
}
// Called under BEGIN IMMEDIATE, before any write (including trigger effects).
// Count full UTF-8 snapshots, including closed incidents. Never prune old rows.
void requireHistoryCapacity(sqlite3* db, const IncidentId& id, std::size_t snapshotBytes, bool finishing) {
    constexpr std::size_t mib = 1024 * 1024;
    const auto reserved = finishing ? 0 : 2 * mib;
    auto incidentLeft = 8 * mib - reserved;
    auto storeLeft = 64 * mib - reserved;
    const Error full{ErrorCode::LimitExceeded, "Incident history capacity exceeded"};
    if (snapshotBytes > incidentLeft || snapshotBytes > storeLeft) throw full;
    incidentLeft -= snapshotBytes;
    storeLeft -= snapshotBytes;
    const auto history = statement(db,
        "SELECT incident_id = ?1, canonical_record_json FROM record_history", id);
    auto* st = history.get();
    while (row(st)) {
        if (sqlite3_column_type(st, 0) != SQLITE_INTEGER || sqlite3_column_type(st, 1) != SQLITE_TEXT ||
            !sqlite3_column_text(st, 1))
            throw Error{ErrorCode::StorageUnavailable, "Cannot measure incident history"};
        const auto bytes = static_cast<std::size_t>(sqlite3_column_bytes(st, 1));
        const bool same = sqlite3_column_int(st, 0) != 0;
        // Subtract only after checking. Even legacy totals cannot overflow.
        if (bytes > storeLeft || (same && bytes > incidentLeft)) throw full;
        storeLeft -= bytes;
        if (same) incidentLeft -= bytes;
    }
}
void archive(sqlite3* db, const IncidentRecord& r, UtcTime at, const std::string& json) {
    writeSql(db, "INSERT INTO record_history VALUES(?1,?2,?3,?4)", r.incident.id, r.recordVersion, at, json);
}
IncidentRecord readRecord(sqlite3* db, const IncidentId& id) {
    auto query = statement(db, R"SQL(
      SELECT h.canonical_record_json FROM incidents i JOIN record_history h USING(incident_id,record_version)
      WHERE i.incident_id=?1 AND i.status=json_extract(h.canonical_record_json,'$.incident.status')
      AND i.incident_revision=json_extract(h.canonical_record_json,'$.incident.revision')
      AND i.kind=json_extract(h.canonical_record_json,'$.incident.kind')
      AND i.detected_at_ms=json_extract(h.canonical_record_json,'$.incident.detectedAt')
      AND i.record_version=json_extract(h.canonical_record_json,'$.recordVersion')
      AND i.unresolved_effects=EXISTS(SELECT 1 FROM attempts t WHERE t.incident_id=i.incident_id
                                         AND t.status IN ('Dispatching','Uncertain'))
      AND (i.closed_at_ms IS NOT NULL)=(i.status IN ('Recovered','Unresolved','Declined'))
      AND i.record_version=(SELECT MAX(record_version) FROM record_history WHERE incident_id=?1)
    )SQL", id);
    if (!row(query.get())) {
        auto found = statement(db, "SELECT 1 FROM incidents WHERE incident_id=?1", id);
        if (row(found.get())) throw Error{ErrorCode::StorageUnavailable, "Incident and history disagree"};
        throw Error{ErrorCode::NotFound, "Unknown incident"};
    }
    const auto json = column(query.get(), 0);
    auto r = codec::Decode(json);
    require(r.incident.id == id && codec::Encode(r) == json, "Snapshot identity or encoding mismatch");
    // A snapshot cannot confer authority. Compare the live relational action,
    // decision, attempt and claim to the committed JSON before returning them.
    auto check = statement(db, R"SQL(
      SELECT 1 WHERE
       (SELECT count(*) FROM attempts WHERE incident_id=?1)=json_array_length(?2,'$.attempts')
       AND NOT EXISTS(
        SELECT 1 FROM json_each(?2,'$.attempts') j
        LEFT JOIN attempts t ON t.attempt_id=j.value->>'id' AND t.incident_id=?1
        LEFT JOIN dispatch_claims c ON c.attempt_id=t.attempt_id
        WHERE t.status IS NOT (j.value->>'status') OR t.plan_id IS NOT (j.value->>'planId')
        OR t.plan_revision IS NOT (j.value->>'planRevision') OR t.approval_id IS NOT (j.value->>'approvalId')
        OR t.prepared_at_ms IS NOT (j.value->>'preparedAt')
        OR t.dispatch_claimed_at_ms IS NOT (j.value->>'dispatchClaimedAt')
        OR c.claimed_at_ms IS NOT t.dispatch_claimed_at_ms)
       -- A missing or additional outcome makes even a Prepared snapshot unsafe to retire.
       AND EXISTS(
        SELECT count(*) FROM json_each(?2,'$.executions') j
        LEFT JOIN attempts t ON t.incident_id=?1 AND t.attempt_id=j.value->>'attemptId'
        LEFT JOIN execution_observations x ON x.attempt_id=t.attempt_id
         AND x.outcome=j.value->>'outcome' AND x.finished_at_ms=j.value->>'finishedAt'
         AND x.failure_json IS (j.value->>'failure')
         AND x.resulting_process_json IS (j.value->>'resultingProcess')
         AND t.status=CASE x.outcome WHEN 'Applied' THEN 'Succeeded' WHEN 'KnownFailure' THEN 'Failed' ELSE 'Uncertain' END
        HAVING count(*)=count(DISTINCT x.attempt_id)
         AND count(*)=(SELECT count(*) FROM execution_observations JOIN attempts USING(attempt_id) WHERE incident_id=?1)
         AND count(*)=(SELECT count(*) FROM attempts WHERE incident_id=?1 AND status IN ('Succeeded','Failed','Uncertain')))
       AND NOT EXISTS(
        SELECT 1 FROM json_each(?2,'$.incident.plans') j LEFT JOIN plans p ON
         p.incident_id=?1 AND p.plan_id=j.value->>'id' AND p.plan_revision=j.value->>'revision'
        WHERE p.action IS NOT (j.value->>'action') OR p.expires_at_ms IS NOT (j.value->>'expiresAt')
         OR p.created_at_ms IS NOT (j.value->>'createdAt') OR p.explanation IS NOT (j.value->>'explanation')
         OR p.target_identity_json IS NOT (j.value->>'expectedProcess'))
       AND NOT EXISTS(
        SELECT 1 FROM json_each(?2,'$.incident.approvals') j LEFT JOIN approvals a ON
         a.incident_id=?1 AND a.approval_id=j.value->>'id'
        WHERE a.decision IS NOT (j.value->>'decision') OR a.plan_id IS NOT (j.value->>'planId')
         OR a.plan_revision IS NOT (j.value->>'planRevision')
         OR a.incident_revision IS NOT (j.value->>'incidentRevision')
         OR a.decided_at_ms IS NOT (j.value->>'decidedAt') OR a.operator_label IS NOT (j.value->>'operatorLabel'))
       -- Each snapshot item must match a distinct row, with no rows left over for this incident.
       AND EXISTS(
        SELECT count(*) FROM json_each(?2,'$.incident.evidence') j LEFT JOIN evidence e ON
         e.incident_id=?1 AND e.evidence_id=j.value->>'id'
         AND e.kind=j.value->>'kind' AND e.observed_at_ms=j.value->>'observedAt'
         AND e.metadata_json=j.value
        HAVING count(*)=count(DISTINCT e.evidence_id)
         AND count(*)=(SELECT count(*) FROM evidence WHERE incident_id=?1))
    )SQL",id,json);
    require(row(check.get()), "Relational records differ from the stored snapshot");
    return r;
}

bool evidenceTimeMatches(const Evidence& evidence) {
    const auto& observation = evidence.observation;
    if (const auto* http = std::get_if<HttpObservation>(&observation))
        return evidence.observedAt == http->observedAt;
    if (const auto* process = std::get_if<ProcessObservation>(&observation))
        return evidence.observedAt == process->observedAt;
    if (const auto* database = std::get_if<DatabaseCheck>(&observation))
        return evidence.observedAt == database->checkedAt;
    return std::holds_alternative<Error>(observation);
}

// The accepted P3 save() receives a record and expected version only. Validate
// exactly one append and re-evaluate its transition. Reject unsupported deltas.
void validateAppend(const IncidentRecord& old, const IncidentRecord& next, UtcTime now) {
    const auto& i = next.incident;
    const auto& prior = old.incident;
    auto prefix = next;
    auto& p = prefix.incident;
    require(next.acceptedEventIds.size() == old.acceptedEventIds.size()+1 &&
            !next.acceptedEventIds.back().empty(), "Expected one event ID");
    IncidentEvent event{next.acceptedEventIds.back(), i.id, prior.revision, now, ControlEvent{}};
    prefix.acceptedEventIds.pop_back();
    prefix.recordVersion = old.recordVersion;
    p.revision = prior.revision;
    p.status = prior.status;
    if (i.evidence.size() == prior.evidence.size()+1) {
        event.payload = i.evidence.back();
        p.evidence.pop_back();
    } else if (i.ruleAudits.size() == prior.ruleAudits.size()+1) {
        std::optional<RepairPlan> plan;
        if (i.plans.size() == prior.plans.size()+1) { plan = i.plans.back(); p.plans.pop_back(); }
        event.payload = DiagnosisResult{i.kind, plan, i.ruleAudits.back(), {}};
        p.ruleAudits.pop_back();
    } else if (i.plans.size() == prior.plans.size()+1) {
        // A manual proposal adds one plan without a diagnosis audit, approval or attempt.
        event.payload = ControlEvent{ControlEventKind::ManualStopProposal, i.plans.back(), "ManualStopProposal"};
        p.plans.pop_back();
    } else if (i.approvals.size() == prior.approvals.size()+1) {
        const auto& approval = i.approvals.back();
        event.payload = approval;
        p.approvals.pop_back();
        if (approval.decision == ApprovalDecision::Approve) {
            require(next.attempts.size() == old.attempts.size()+1, "Approval must prepare exactly one attempt");
            const auto& a = next.attempts.back();
            require(!a.id.empty() && a.status == A::Prepared && !a.dispatchClaimedAt && a.incidentId == i.id &&
                    a.approvalId == approval.id && a.planId == approval.planId && a.planRevision == approval.planRevision &&
                    a.preparedAt >= approval.decidedAt && a.preparedAt <= now, "Invalid preparation");
            prefix.attempts.pop_back();
        }
    } else if (next.executions.size() == old.executions.size()+1) {
        const auto& x = next.executions.back();
        event.payload = x;
        prefix.executions.pop_back();
        require(!old.attempts.empty() && next.attempts.size() == old.attempts.size() &&
                old.attempts.back().id == x.attemptId && next.attempts.back().status ==
                (x.outcome == ExecutionOutcome::Applied ? A::Succeeded :
                 x.outcome == ExecutionOutcome::KnownFailure ? A::Failed : A::Uncertain), "Invalid result");
        prefix.attempts.back().status = old.attempts.back().status;
    } else if (next.verifications.size() == old.verifications.size()+1) {
        event.payload = next.verifications.back();
        prefix.verifications.pop_back();
    } else {
        require(i.status == S::Diagnosing && (prior.status == S::Detected || prior.status == S::AwaitingApproval),
                "Unknown record delta");
        event.payload = ControlEvent{prior.status == S::Detected ? ControlEventKind::BeginDiagnosis :
                                    ControlEventKind::PlanInvalidated, {}, {}};
    }
    require(codec::Encode(prefix) == codec::Encode(old), "Prior immutable data changed");
    const auto transition = IncidentStateMachine{}.apply(old,event);
    const auto* t = std::get_if<Transition>(&transition);
    require(t && t->to == i.status && t->nextRevision == i.revision, "Invalid persisted transition");
    if (const auto* batch = std::get_if<VerificationBatch>(&event.payload); batch && t->to == S::NeedsReview) {
        for (const auto& evidence : batch->evidence)
            require(evidenceTimeMatches(evidence), "Verification evidence timestamp mismatch");
    }
}

void validateText(std::string_view text, const char* headerError) {
    constexpr std::string_view headers[] = {
        "Authorization:", "Proxy-Authorization:", "Cookie:", "Set-Cookie:"
    };
    const auto trimLeft = [](std::string_view line) {
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
            line.remove_prefix(1);
        return line;
    };
    const auto isStartLine = [&](std::string_view line) {
        const auto nextWord = [&] {
            const auto word = line.substr(0, line.find_first_of(" \t"));
            line = trimLeft(line.substr(word.size()));
            return word;
        };
        const auto isVersion = [](std::string_view word) {
            return word == "HTTP/1.0" || word == "HTTP/1.1";
        };
        const auto first = nextWord();
        if (first == "GET" || first == "POST") {
            const auto target = nextWord();
            const auto version = nextWord();
            return !target.empty() && isVersion(version) && line.empty();
        }
        if (!isVersion(first)) return false;
        const auto status = nextWord();
        return status.size() == 3 && status.find_first_not_of("0123456789") == std::string_view::npos;
    };
    const auto isHeaderLine = [](std::string_view line) {
        constexpr std::string_view nameChars =
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'*+-.^_`|~";
        const auto colon = line.find(':');
        return colon != std::string_view::npos && colon != 0 &&
               line.substr(0, colon).find_first_not_of(nameChars) == std::string_view::npos;
    };
    bool inHeaders = false;
    while (!text.empty()) {
        const auto lf = text.find('\n');
        auto line = text.substr(0, lf);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const auto trimmed = trimLeft(line);
        const auto startsWith = [trimmed](std::string_view prefix) {
            return trimmed.size() >= prefix.size() &&
                   sqlite3_strnicmp(trimmed.data(), prefix.data(), static_cast<int>(prefix.size())) == 0;
        };
        for (const auto header : headers) {
            if (startsWith(header))
                throw Error{ErrorCode::Conflict, headerError};
        }
        constexpr std::string_view apiKey = "X-API-Key:";
        constexpr std::string_view bearer = "Bearer";
        if (startsWith(apiKey) && !trimLeft(trimmed.substr(apiKey.size())).empty())
            throw Error{ErrorCode::Conflict, "Sensitive credential"};
        if (startsWith(bearer) && trimmed.find_first_of(" \t") == bearer.size()) {
            constexpr std::string_view tokenChars =
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~+/";
            auto token = trimLeft(trimmed.substr(bearer.size()));
            while (!token.empty() && (token.back() == ' ' || token.back() == '\t'))
                token.remove_suffix(1);
            while (!token.empty() && token.back() == '=')
                token.remove_suffix(1);
            if (!token.empty() && token.find_first_not_of(tokenChars) == std::string_view::npos)
                throw Error{ErrorCode::Conflict, "Sensitive credential"};
        }
        // The blank line must have its own line ending.
        if (lf == std::string_view::npos) break;
        require(!inHeaders || !line.empty(), "Raw HTTP message");
        const bool validChars = std::all_of(line.begin(), line.end(), [](unsigned char c) {
            return c == '\t' || (c >= ' ' && c != 0x7f);
        });
        // An invalid header ends this candidate but can itself be a new start line.
        inHeaders = validChars && ((inHeaders && isHeaderLine(line)) || isStartLine(trimmed));
        text.remove_prefix(lf + 1);
    }
}

void validateIdentifier(std::string_view value) {
    validateText(value, "Sensitive HTTP header in identifier");
}

void validateIdentityText(const ProcessIdentity& identity) {
    validateIdentifier(identity.controllerSessionId);
    validateIdentifier(identity.creationToken);
}

void validateFlowText(const FlowKey& flow) {
    validateText(flow.clientAddress, "Sensitive HTTP header in address");
    validateText(flow.serverAddress, "Sensitive HTTP header in address");
}

void validateEvidenceText(const Evidence& evidence) {
    validateIdentifier(evidence.id);
    const auto& observation = evidence.observation;
    if (const auto* failure = std::get_if<Error>(&observation)) {
        validateText(failure->sanitizedMessage, "Sensitive HTTP header in evidence");
    } else if (const auto* database = std::get_if<DatabaseCheck>(&observation)) {
        validateText(database->sanitizedDetail, "Sensitive HTTP header in evidence");
        validateIdentityText(database->checkedGeneration);
        validateIdentifier(database->configuredDatabaseKey);
    } else if (const auto* process = std::get_if<ProcessObservation>(&observation)) {
        validateIdentityText(process->identity);
    } else if (const auto* http = std::get_if<HttpObservation>(&observation)) {
        validateFlowText(http->flow);
        if (const auto& snapshot = http->ownerSnapshot) {
            validateFlowText(snapshot->flow);
            if (snapshot->expectedTarget)
                validateIdentityText(*snapshot->expectedTarget);
        }
    }
}

// History stores the entire incident, including unchanged text from earlier versions.
// Check only the candidate snapshot, after request validation and before any row write.
void validateSnapshotText(const IncidentRecord& r) {
    const auto& i = r.incident;
    validateIdentifier(i.id);
    for (const auto& id : r.acceptedEventIds)
        validateIdentifier(id);
    for (const auto& evidence : i.evidence)
        validateEvidenceText(evidence);
    for (const auto& plan : i.plans) {
        validateIdentifier(plan.id);
        validateIdentifier(plan.incidentId);
        validateIdentityText(plan.expectedProcess);
        for (const auto& ref : plan.evidenceRefs)
            validateIdentifier(ref);
        validateText(plan.explanation, "Sensitive HTTP header in decision text");
    }
    for (const auto& approval : i.approvals) {
        validateIdentifier(approval.id);
        validateIdentifier(approval.planId);
        validateIdentifier(approval.incidentId);
        validateText(approval.operatorLabel, "Sensitive HTTP header in decision text");
    }
    for (const auto& audit : i.ruleAudits) {
        validateText(audit.rulesetVersion, "Sensitive HTTP header in rule audit");
        if (audit.matchedRuleId) validateIdentifier(*audit.matchedRuleId);
        for (const auto& ref : audit.evidenceRefs)
            validateIdentifier(ref);
    }
    for (const auto& attempt : r.attempts) {
        validateIdentifier(attempt.id);
        validateIdentifier(attempt.incidentId);
        validateIdentifier(attempt.planId);
        validateIdentifier(attempt.approvalId);
    }
    for (const auto& termination : r.preparedTerminations) {
        validateIdentifier(termination.attemptId);
        validateIdentifier(termination.reasonCode);
    }
    for (const auto& execution : r.executions) {
        validateIdentifier(execution.attemptId);
        if (execution.failure)
            validateText(execution.failure->sanitizedMessage, "Sensitive HTTP header in execution failure");
        if (execution.resultingProcess)
            validateIdentityText(execution.resultingProcess->identity);
    }
    for (const auto& batch : r.verifications) {
        validateIdentifier(batch.attemptId);
        for (const auto& evidence : batch.evidence)
            validateEvidenceText(evidence);
    }
}
} // namespace

SqliteIncidentRepository::SqliteIncidentRepository(SqliteConfiguration config)
    : configuration_(std::move(config)), database_(nullptr) {
    const auto& path = configuration_.databasePath;
    const bool fresh = configuration_.openMode == SqliteOpenMode::InitializeNew;
    if (path.empty() || path.find('\0') != std::string::npos ||
        !std::filesystem::u8path(path).is_absolute() || configuration_.busyTimeout.count() < 0 ||
        configuration_.busyTimeout.count() > 5000) throw std::invalid_argument("Invalid SQLite configuration");
    // Reserve only a new test file. OpenExisting never creates a missing store.
    if (fresh) {
        const HANDLE h = CreateFileW(std::filesystem::u8path(path).c_str(), GENERIC_WRITE, 0, nullptr,
                                     CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot reserve fresh incident database");
        CloseHandle(h);
    }
    try {
        sqlCheck(sqlite3_open_v2(path.c_str(), &database_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr));
        sqlCheck(sqlite3_busy_timeout(database_, static_cast<int>(configuration_.busyTimeout.count())));
        writeSql(database_, "PRAGMA foreign_keys=ON");
        if (fresh) {
            auto wal = statement(database_, "PRAGMA journal_mode=WAL");
            require(row(wal.get()) && column(wal.get(),0)=="wal", "WAL unavailable");
            wal.reset();
            writeSql(database_, "BEGIN IMMEDIATE");
            sqlCheck(sqlite3_exec(database_, rs25Schema, nullptr, nullptr, nullptr));
            writeSql(database_, "PRAGMA application_id=1381184053");
            writeSql(database_, "PRAGMA user_version=1");
            writeSql(database_, "COMMIT");
        }
        writeSql(database_, "PRAGMA synchronous=FULL");
        auto mode = statement(database_, "SELECT 1 FROM pragma_application_id,pragma_user_version,pragma_journal_mode,"
            "pragma_foreign_keys WHERE application_id=1381184053 AND user_version=1 AND journal_mode='wal' AND foreign_keys=1");
        require(row(mode.get()), "Unexpected database type or journal mode");
        auto fk = statement(database_, "PRAGMA foreign_key_check");
        require(!row(fk.get()), "Incident foreign keys invalid");
        if (!fresh) {
            // Header values alone cannot identify this schema. Build the reference
            // in memory so opening an existing file never installs or repairs DDL.
            sqlite3* raw = nullptr;
            const int rc = sqlite3_open_v2(":memory:", &raw,
                SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
            const std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> reference(raw, sqlite3_close_v2);
            sqlCheck(rc);
            sqlCheck(sqlite3_exec(reference.get(), rs25Schema, nullptr, nullptr, nullptr));

            // Ignore SQLite's own auto-indexes and statistics, never application objects.
            constexpr char objects[] = "SELECT type,name,tbl_name,sql FROM main.sqlite_schema "
                "WHERE name NOT GLOB 'sqlite_*' ORDER BY type,name";
            auto expected = statement(reference.get(), objects);
            auto actual = statement(database_, objects);
            while (row(expected.get())) {
                require(row(actual.get()), "Missing incident schema object");
                for (int i = 0; i < 4; ++i)
                    require(column(actual.get(), i) == column(expected.get(), i), "Unexpected incident schema");
            }
            require(!row(actual.get()), "Extra incident schema object");
        }
    } catch (...) {
        sqlite3_close(database_);
        database_ = nullptr;
        throw std::runtime_error("Cannot initialize or validate isolated incident storage");
    }
}
SqliteIncidentRepository::~SqliteIncidentRepository() {sqlite3_close(database_);}

Result<IncidentRecord> SqliteIncidentRepository::load(const IncidentId& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return transaction<IncidentRecord>(database_, false, [&]{return readRecord(database_, id);});
}
Result<std::vector<IncidentRecord>> SqliteIncidentRepository::loadPending() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return transaction<std::vector<IncidentRecord>>(database_, false, [&]{
        auto query = statement(database_, "SELECT incident_id FROM incidents WHERE closed_at_ms IS NULL LIMIT 2");
        std::vector<IncidentRecord> result;
        while (row(query.get())) result.push_back(readRecord(database_, column(query.get(),0)));
        return result;
    });
}
Result<std::vector<IncidentRecord>> SqliteIncidentRepository::history(std::size_t offset, std::size_t limit) const {
    if (!limit || limit > 100) return Error{ErrorCode::LimitExceeded,"Invalid history page size"};
    std::lock_guard<std::mutex> lock(mutex_);
    return transaction<std::vector<IncidentRecord>>(database_, false, [&]{
        auto query = statement(database_, "SELECT incident_id,record_version,canonical_record_json FROM record_history "
            "ORDER BY committed_at_ms DESC,rowid DESC LIMIT ?1 OFFSET ?2",limit,offset);
        std::vector<IncidentRecord> result;
        while (row(query.get())) {
            require(sqlite3_column_type(query.get(), 0) == SQLITE_TEXT &&
                    sqlite3_column_type(query.get(), 1) == SQLITE_INTEGER &&
                    sqlite3_column_type(query.get(), 2) == SQLITE_TEXT, "Invalid history row types");
            const auto json = column(query.get(), 2);
            auto record = codec::Decode(json);
            const auto version = sqlite3_column_int64(query.get(), 1);
            require(version > 0 &&
                    record.incident.id == column(query.get(), 0) &&
                    record.recordVersion == static_cast<Version>(version) &&
                    codec::Encode(record) == json, "Snapshot identity or encoding mismatch");
            result.push_back(std::move(record));
        }
        return result;
    });
}

Result<SaveReceipt> SqliteIncidentRepository::save(const IncidentRecord& r, Version expected) {
    std::lock_guard<std::mutex> lock(mutex_);
    return transaction<SaveReceipt>(database_, true, [&]{
        const auto at = utc();
        const auto& i = r.incident;
        auto* db = database_;
        const auto& id = i.id;
        require(!id.empty() && r.recordVersion && r.recordVersion == expected + 1 &&
                !r.acceptedEventIds.empty(), "Bad record identity or version");
        const auto json = codec::Encode(r);
        require(codec::Encode(codec::Decode(json)) == json, "Invalid record encoding");
        IncidentRecord old{};
        if (!expected) {
            require(i.revision==1 && i.status==S::Detected && r.attempts.empty() && r.executions.empty() &&
                    r.verifications.empty() && r.preparedTerminations.empty() && i.plans.empty() &&
                    i.approvals.empty() && i.ruleAudits.empty() && r.acceptedEventIds.size()==1 &&
                    !r.acceptedEventIds.front().empty() && i.evidence.size()==1 && !i.evidence.front().id.empty(),
                    "A new incident must start with one observation");
            require(evidenceTimeMatches(i.evidence.front()), "Initial evidence timestamp mismatch");
            // BEGIN IMMEDIATE serializes this check and the insert across connections.
            // The active slot belongs to this database, regardless of path spelling.
            const auto pending = statement(db, "SELECT 1 FROM incidents WHERE closed_at_ms IS NULL LIMIT 1");
            require(!row(pending.get()), "An incident is already active in this store");
        } else {
            old = readRecord(db,id);
            if (old.recordVersion != expected) throw Error{ErrorCode::Stale,"Stale incident store revision"};
            validateAppend(old,r,at);
        }
        validateSnapshotText(r);
        // Only an actual validated result or verification delta may use reserve.
        const bool finishing = r.executions.size() > old.executions.size() ||
                               r.verifications.size() > old.verifications.size();
        requireHistoryCapacity(db, id, json.size(), finishing);
        if (!expected) {
            writeSql(db,"INSERT INTO incidents(incident_id,target_key,record_version,incident_revision,status,kind,detected_at_ms)"
                        " VALUES(?1,?2,1,1,'Detected',json_extract(?3,'$.incident.kind'),?4)",
                     id, configuration_.databasePath, json, i.detectedAt);
        }
        const auto& prior = old.incident;
        if (i.evidence.size() > prior.evidence.size()) {
            const auto& e = i.evidence.back();
            writeSql(db, "INSERT INTO evidence VALUES(?1,?2,?3,json_extract(?4,'$.incident.evidence[#-1].kind'),"
                         "json_extract(?4,'$.incident.evidence[#-1]'))",id,e.id,e.observedAt,json);
        }
        if (i.plans.size() > prior.plans.size()) {
            const auto& p = i.plans.back();
            writeSql(db,"INSERT INTO plans VALUES(?1,?2,?3,json_extract(?4,'$.incident.plans[#-1].action'),"
                        "json_extract(?4,'$.incident.plans[#-1].expectedProcess'),?5,?6,?7)",
                     id,p.id,p.revision,json,p.createdAt,p.expiresAt,p.explanation);
            for (const auto& ref : p.evidenceRefs)
                writeSql(db,"INSERT INTO plan_evidence VALUES(?1,?2,?3,?4)",id,p.id,p.revision,ref);
        }
        if (i.ruleAudits.size() > prior.ruleAudits.size()) {
            const auto& a = i.ruleAudits.back();
            writeSql(db,"INSERT INTO rule_audits VALUES(?1,?2,?3,json_extract(?4,'$.incident.ruleAudits[#-1].matchedRuleId'),"
                        "?5,json_extract(?4,'$.incident.ruleAudits[#-1]'))",r.acceptedEventIds.back(),id,a.rulesetVersion,json,a.evaluatedAt);
        }
        if (i.approvals.size() > prior.approvals.size()) {
            const auto& a = i.approvals.back();
            writeSql(db,"INSERT INTO approvals VALUES(?1,?2,?3,?4,?5,json_extract(?6,'$.incident.approvals[#-1].decision'),?7,?8)",
                     a.id,id,a.planId,a.planRevision,a.incidentRevision,json,a.decidedAt,a.operatorLabel);
        }
        if (r.attempts.size() > old.attempts.size()) {
            const auto& a = r.attempts.back();
            writeSql(db,"INSERT INTO attempts VALUES(?1,?2,?3,?4,?5,'Prepared',?6,NULL)",
                     a.id,id,a.planId,a.planRevision,a.approvalId,a.preparedAt);
        }
        if (r.executions.size() > old.executions.size()) {
            const auto& x = r.executions.back();
            writeSql(db,"INSERT INTO execution_observations VALUES(?1,json_extract(?2,'$.executions[#-1].outcome'),"
                        "json_extract(?2,'$.executions[#-1].resultingProcess'),json_extract(?2,'$.executions[#-1].failure'),?3)",
                     x.attemptId,json,x.finishedAt);
            writeSql(db,"UPDATE attempts SET status=json_extract(?1,'$.attempts[#-1].status') "
                        "WHERE attempt_id=?2 AND incident_id=?3 AND status='Dispatching'",json,x.attemptId,id);
            require(sqlite3_changes(db)==1, "Attempt is not dispatching");
        }
        if (r.verifications.size() > old.verifications.size()) {
            const auto& v = r.verifications.back();
            writeSql(db,"INSERT INTO verification_batches VALUES(?1,?2,?3,json_extract(?4,'$.verifications[#-1].processCheck'),"
                        "json_extract(?4,'$.verifications[#-1].databaseCheck'),json_extract(?4,'$.verifications[#-1].functionalCheck'),"
                        "json_extract(?4,'$.verifications[#-1]'))",r.acceptedEventIds.back(),v.attemptId,at,json);
        }
        if (expected) {
            writeSql(db,"UPDATE incidents SET record_version=?1,incident_revision=?2,status=json_extract(?3,'$.incident.status'),"
                    "closed_at_ms=CASE WHEN json_extract(?3,'$.incident.status') IN ('Recovered','Declined','Unresolved') THEN ?4 END,"
                    "unresolved_effects=EXISTS(SELECT 1 FROM attempts WHERE incident_id=?5 AND status IN ('Dispatching','Uncertain')) "
                    "WHERE incident_id=?5 AND record_version=?6",r.recordVersion,i.revision,json,at,id,expected);
            require(sqlite3_changes(db)==1,"Incident revision conflict");
        }
        writeSql(db,"INSERT INTO accepted_events VALUES(?1,?2,?3,?4)",r.acceptedEventIds.back(),id,hashRecord(json),at);
        archive(db,r,at,json);
        require(codec::Encode(readRecord(db,id)) == json, "Incomplete transaction");
        return SaveReceipt{id,r.recordVersion,at};
    });
}

Result<DispatchReceipt> SqliteIncidentRepository::claimDispatch(const IncidentId& id, const AttemptId& aid,
                                                              Version expected, UtcTime now) {
    std::lock_guard<std::mutex> lock(mutex_);
    return transaction<DispatchReceipt>(database_, true, [&] {
        auto r = readRecord(database_,id);
        auto& i = r.incident;
        if (r.recordVersion != expected) throw Error{ErrorCode::Stale,"Stale claim"};
        require(i.status==S::AwaitingApproval && !r.attempts.empty() && !i.approvals.empty() &&
                !i.plans.empty() && now <= utc(), "Invalid claim");
        auto& a = r.attempts.back();
        const auto& plan = i.plans.back();
        const auto& decision = i.approvals.back();
        require(a.id==aid && a.status==A::Prepared && !a.dispatchClaimedAt && a.preparedAt<=now &&
                a.approvalId==decision.id && decision.incidentRevision==i.revision &&
                plan.id==a.planId && plan.revision==a.planRevision && decision.decision==ApprovalDecision::Approve &&
                now < plan.expiresAt && utc() < plan.expiresAt, "Stale or mismatched attempt");
        validateSnapshotText(r);
        // Measure the proposed claim, not the smaller prepared snapshot.
        a.status=A::Dispatching;
        a.dispatchClaimedAt=now;
        i.status=S::Executing;
        ++i.revision;
        ++r.recordVersion;
        const auto json = codec::Encode(r);
        requireHistoryCapacity(database_, id, json.size(), false);
        // The P3 trigger performs the only live state/revision update.
        writeSql(database_,"INSERT INTO dispatch_claims VALUES(?1,?2,?3)",aid,expected,now);
        archive(database_,r,now,json);
        require(readRecord(database_,id).recordVersion==expected+1,"Claim is incomplete");
        return DispatchReceipt{aid,id,r.recordVersion,now};
    });
}

Result<SaveReceipt> SqliteIncidentRepository::terminatePreparedAttempt(const IncidentId& id, const AttemptId& aid,
    Version expected, UtcTime now, const std::string& reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    return transaction<SaveReceipt>(database_,true,[&]{
        auto r=readRecord(database_,id);
        if (r.recordVersion!=expected) throw Error{ErrorCode::Stale,"Stale retirement"};
        require(!r.attempts.empty() && r.attempts.back().id==aid && r.attempts.back().status==A::Prepared,
                "Only an unclaimed attempt can be retired");
        r.preparedTerminations.push_back({aid,now,reason});
        ++r.recordVersion;
        validateSnapshotText(r);
        const auto json = codec::Encode(r);
        requireHistoryCapacity(database_, id, json.size(), true);
        writeSql(database_,"INSERT INTO prepared_attempt_terminations VALUES(?1,?2,?3,?4)",aid,now,expected,reason);
        archive(database_,r,now,json);
        require(readRecord(database_,id).recordVersion==expected+1,"Retirement failed");
        return SaveReceipt{id,r.recordVersion,now};
    });
}
} // namespace rivive::p3_draft
