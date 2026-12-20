#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <bcrypt.h>
#include <sqlite3.h>

#include "IncidentJsonCodecInternal.h"
#include "p3_draft.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace p3 = rivive::p3_draft;
namespace codec = rivive::rs24::incident_codec_detail;
namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::system_clock;
using Cell = std::pair<int, std::string>;
using Row = std::vector<Cell>;
using TableRows = std::map<std::string, std::vector<Row>>;

constexpr char kHex[] = "0123456789abcdef";
constexpr char kOverflowMessage[] = "SQLite integer overflow";
constexpr char kBadIdentityMessage[] = "Bad record identity or version";

void Require(bool condition, const std::string& message) {
	if (!condition) throw std::runtime_error(message);
}

std::string NewRunId() {
	std::array<unsigned char, 16> bytes{};
	const NTSTATUS status = BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
		BCRYPT_USE_SYSTEM_PREFERRED_RNG);
	Require(status == 0, "BCryptGenRandom failed: " + std::to_string(status));
	std::string id;
	id.reserve(bytes.size() * 2);
	for (const auto byte : bytes) {
		id.push_back(kHex[byte >> 4]);
		id.push_back(kHex[byte & 0x0f]);
	}
	return id;
}

p3::UtcTime Now() {
	return std::chrono::time_point_cast<std::chrono::milliseconds>(Clock::now());
}

std::string ErrorCodeName(p3::ErrorCode code) {
	switch (code) {
	case p3::ErrorCode::InvalidArgument: return "InvalidArgument";
	case p3::ErrorCode::NotFound: return "NotFound";
	case p3::ErrorCode::Conflict: return "Conflict";
	case p3::ErrorCode::OverlapRejected: return "OverlapRejected";
	case p3::ErrorCode::Busy: return "Busy";
	case p3::ErrorCode::Unsupported: return "Unsupported";
	case p3::ErrorCode::NotOwner: return "NotOwner";
	case p3::ErrorCode::Stale: return "Stale";
	case p3::ErrorCode::Expired: return "Expired";
	case p3::ErrorCode::ApprovalRequired: return "ApprovalRequired";
	case p3::ErrorCode::StorageUnavailable: return "StorageUnavailable";
	case p3::ErrorCode::OutcomeUncertain: return "OutcomeUncertain";
	case p3::ErrorCode::LimitExceeded: return "LimitExceeded";
	case p3::ErrorCode::InternalError: return "InternalError";
	}
	throw std::runtime_error("unknown ErrorCode value");
}

class TemporaryDirectory final {
public:
	TemporaryDirectory(const std::string& runId, const std::string& caseName) {
		path_ = fs::temp_directory_path() / ("RS24_W15_" + caseName + "_" + runId);
		std::error_code error;
		if (!fs::create_directory(path_, error)) {
			if (error) throw fs::filesystem_error("create W15 test directory", path_, error);
			throw std::runtime_error("W15 temporary directory already exists: " + path_.u8string());
		}
	}

	~TemporaryDirectory() {
		if (!removed_) std::cerr << "PRESERVED_TEST_DIRECTORY=" << path_.u8string() << '\n';
	}

	TemporaryDirectory(const TemporaryDirectory&) = delete;
	TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;

	const fs::path& Path() const noexcept { return path_; }

	void Remove() {
		std::error_code error;
		fs::remove_all(path_, error);
		if (error) throw fs::filesystem_error("remove W15-owned test directory", path_, error);
		removed_ = true;
	}

private:
	fs::path path_;
	bool removed_ = false;
};

class Database final {
public:
	Database(const fs::path& path, int flags) {
		const std::string utf8Path = path.u8string();
		const int result = sqlite3_open_v2(utf8Path.c_str(), &database_, flags | SQLITE_OPEN_FULLMUTEX, nullptr);
		if (result != SQLITE_OK) {
			const std::string detail = database_ ? sqlite3_errmsg(database_) : sqlite3_errstr(result);
			if (database_) sqlite3_close_v2(database_);
			database_ = nullptr;
			throw std::runtime_error("SQLite open failed: " + detail);
		}
	}

	~Database() {
		if (database_) sqlite3_close_v2(database_);
	}

	Database(const Database&) = delete;
	Database& operator=(const Database&) = delete;

	sqlite3* Get() const noexcept { return database_; }

	void Close() {
		if (!database_) return;
		const int result = sqlite3_close_v2(database_);
		if (result != SQLITE_OK) throw std::runtime_error("SQLite close failed: " + std::string(sqlite3_errstr(result)));
		database_ = nullptr;
	}

private:
	sqlite3* database_ = nullptr;
};

class Statement final {
public:
	Statement(sqlite3* database, const char* sql) : database_(database) {
		const int result = sqlite3_prepare_v2(database_, sql, -1, &statement_, nullptr);
		if (result != SQLITE_OK) {
			const std::string detail = sqlite3_errmsg(database_);
			if (statement_) sqlite3_finalize(statement_);
			statement_ = nullptr;
			throw std::runtime_error("SQLite prepare failed: " + detail + " SQL=" + sql);
		}
	}

	~Statement() {
		if (statement_) sqlite3_finalize(statement_);
	}

	Statement(const Statement&) = delete;
	Statement& operator=(const Statement&) = delete;

	void BindText(int index, const std::string& value) {
		Require(value.size() <= static_cast<std::size_t>((std::numeric_limits<int>::max)()),
			"SQLite test text exceeds bind length");
		const int result = sqlite3_bind_text(statement_, index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT);
		Check(result, "bind text");
	}

	void BindInt64(int index, sqlite3_int64 value) {
		Check(sqlite3_bind_int64(statement_, index, value), "bind int64");
	}

	bool StepRow() {
		const int result = sqlite3_step(statement_);
		if (result == SQLITE_ROW) return true;
		if (result == SQLITE_DONE) return false;
		ThrowSqlite("step", result);
	}

	void StepDone() {
		Require(!StepRow(), "SQLite statement unexpectedly returned a row");
	}

	sqlite3_stmt* Get() const noexcept { return statement_; }

private:
	void Check(int result, const char* operation) {
		if (result != SQLITE_OK) ThrowSqlite(operation, result);
	}

	[[noreturn]] void ThrowSqlite(const char* operation, int result) const {
		throw std::runtime_error(std::string("SQLite ") + operation + " failed (" +
			std::to_string(result) + "): " + sqlite3_errmsg(database_));
	}

	sqlite3* database_;
	sqlite3_stmt* statement_ = nullptr;
};

void Exec(sqlite3* database, const char* sql) {
	char* detail = nullptr;
	const int result = sqlite3_exec(database, sql, nullptr, nullptr, &detail);
	if (result == SQLITE_OK) return;
	const std::string message = detail ? detail : sqlite3_errmsg(database);
	sqlite3_free(detail);
	throw std::runtime_error("SQLite exec failed (" + std::to_string(result) + "): " + message);
}

void EnableForeignKeys(sqlite3* database) {
	Exec(database, "PRAGMA foreign_keys=ON");
	Statement foreignKeys(database, "PRAGMA foreign_keys");
	Require(foreignKeys.StepRow() && sqlite3_column_type(foreignKeys.Get(), 0) == SQLITE_INTEGER &&
		sqlite3_column_int64(foreignKeys.Get(), 0) == 1, "SQLite connection did not enable foreign_keys");
	Require(!foreignKeys.StepRow(), "PRAGMA foreign_keys returned multiple rows");
}

std::string SqlText(sqlite3_stmt* statement, int column) {
	Require(sqlite3_column_type(statement, column) == SQLITE_TEXT, "verification value is not TEXT");
	const auto* text = sqlite3_column_text(statement, column);
	const int size = sqlite3_column_bytes(statement, column);
	Require(text != nullptr && size >= 0, "verification TEXT value is invalid");
	return {reinterpret_cast<const char*>(text), static_cast<std::size_t>(size)};
}

sqlite3_int64 SqlInt64(sqlite3_stmt* statement, int column) {
	Require(sqlite3_column_type(statement, column) == SQLITE_INTEGER, "verification value is not INTEGER");
	return sqlite3_column_int64(statement, column);
}

Cell ReadCell(sqlite3_stmt* statement, int column) {
	const int type = sqlite3_column_type(statement, column);
	switch (type) {
	case SQLITE_INTEGER:
		return {type, std::to_string(sqlite3_column_int64(statement, column))};
	case SQLITE_FLOAT:
		throw std::runtime_error("unexpected SQLite REAL in logical snapshot");
	case SQLITE_TEXT: {
		const auto* bytes = sqlite3_column_text(statement, column);
		const int size = sqlite3_column_bytes(statement, column);
		Require(bytes != nullptr && size >= 0, "invalid TEXT while taking SQL snapshot");
		return {type, std::string(reinterpret_cast<const char*>(bytes), static_cast<std::size_t>(size))};
	}
	case SQLITE_BLOB: {
		const auto* bytes = sqlite3_column_blob(statement, column);
		const int size = sqlite3_column_bytes(statement, column);
		Require(size == 0 || bytes != nullptr, "invalid BLOB while taking SQL snapshot");
		return {type, size == 0 ? std::string{} : std::string(static_cast<const char*>(bytes), static_cast<std::size_t>(size))};
	}
	case SQLITE_NULL:
		return {type, {}};
	default:
		throw std::runtime_error("unknown SQLite storage class in SQL snapshot");
	}
}

using SchemaRows = std::vector<Row>;
struct LogicalSnapshot final {
	SchemaRows schema;
	TableRows tables;

	bool operator==(const LogicalSnapshot& other) const {
		return schema == other.schema && tables == other.tables;
	}
};

std::string QuoteIdentifier(const std::string& identifier) {
	std::string quoted = "\"";
	for (const char character : identifier) {
		if (character == '"') quoted += '"';
		quoted += character;
	}
	quoted += '"';
	return quoted;
}

void VerifyIntegrity(sqlite3* database) {
	{
		Statement check(database, "PRAGMA quick_check");
		Require(check.StepRow() && SqlText(check.Get(), 0) == "ok", "PRAGMA quick_check did not return ok");
		Require(!check.StepRow(), "PRAGMA quick_check returned more than one row");
	}
	{
		Statement check(database, "PRAGMA foreign_key_check");
		Require(!check.StepRow(), "PRAGMA foreign_key_check returned a violation");
	}
}

LogicalSnapshot CaptureSnapshot(const fs::path& path) {
	Database database(path, SQLITE_OPEN_READONLY);
	EnableForeignKeys(database.Get());
	VerifyIntegrity(database.Get());
	LogicalSnapshot snapshot;
	std::vector<std::string> tableNames;
	{
		Statement schema(database.Get(),
			"SELECT type,name,tbl_name,sql FROM sqlite_schema "
			"WHERE name NOT LIKE 'sqlite_%' ORDER BY type,name");
		while (schema.StepRow()) {
			Row row;
			for (int column = 0; column < sqlite3_column_count(schema.Get()); ++column) {
				row.push_back(ReadCell(schema.Get(), column));
			}
			if (row.size() == 4 && row[0].second == "table") tableNames.push_back(row[1].second);
			snapshot.schema.push_back(std::move(row));
		}
	}
	for (const auto& table : tableNames) {
		Statement rows(database.Get(), ("SELECT * FROM " + QuoteIdentifier(table)).c_str());
		auto& tableRows = snapshot.tables[table];
		while (rows.StepRow()) {
			Row row;
			for (int column = 0; column < sqlite3_column_count(rows.Get()); ++column) {
				row.push_back(ReadCell(rows.Get(), column));
			}
			tableRows.push_back(std::move(row));
		}
		std::sort(tableRows.begin(), tableRows.end());
	}
	database.Close();
	return snapshot;
}

std::string HashRecord(const std::string& encoded) {
	std::array<unsigned char, 32> digest{};
	const NTSTATUS status = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
		reinterpret_cast<PUCHAR>(const_cast<char*>(encoded.data())), static_cast<ULONG>(encoded.size()),
		digest.data(), static_cast<ULONG>(digest.size()));
	Require(status == 0, "BCryptHash failed: " + std::to_string(status));
	std::string result = "record-sha256:";
	result.reserve(result.size() + digest.size() * 2);
	for (const auto byte : digest) {
		result.push_back(kHex[byte >> 4]);
		result.push_back(kHex[byte & 0x0f]);
	}
	return result;
}

p3::SqliteConfiguration Configuration(const fs::path& path, p3::SqliteOpenMode mode) {
	return {path.u8string(), std::chrono::milliseconds{2000}, mode};
}

p3::IncidentRecord MakeInitialRecord(const std::string& incidentId, const std::string& eventId,
	p3::Version recordVersion, p3::UtcTime detectedAt) {
	p3::Evidence evidence{"w15-seed-evidence", detectedAt, p3::EvidenceKind::Failure,
		p3::Error{p3::ErrorCode::InvalidArgument, "synthetic W15 seed observation"}};
	p3::Incident incident{incidentId, 1, p3::IncidentStatus::Detected, p3::IncidentKind::Unknown,
		detectedAt, {std::move(evidence)}, {}, {}, {}};
	return {recordVersion, std::move(incident), {}, {}, {}, {}, {eventId}};
}

void InsertSeedRows(sqlite3* database, const fs::path& databasePath, const p3::IncidentRecord& seed,
	p3::UtcTime committedAt) {
	const std::string json = codec::Encode(seed);
	const std::string pathKey = databasePath.u8string();
	const auto versionLimit = static_cast<p3::Version>((std::numeric_limits<sqlite3_int64>::max)());
	Require(seed.recordVersion > 0 && seed.recordVersion <= versionLimit,
		"seed record version is outside SQLite's signed integer range");
	const sqlite3_int64 version = static_cast<sqlite3_int64>(seed.recordVersion);
	const sqlite3_int64 time = committedAt.time_since_epoch().count();
	const auto& evidence = seed.incident.evidence.back();
	const std::string eventHash = HashRecord(json);

	Statement incident(database,
		"INSERT INTO incidents(incident_id,target_key,record_version,incident_revision,status,kind,detected_at_ms) "
		"VALUES(?1,?2,?3,?4,'Detected','Unknown',?5)");
	incident.BindText(1, seed.incident.id);
	incident.BindText(2, pathKey);
	incident.BindInt64(3, version);
	incident.BindInt64(4, static_cast<sqlite3_int64>(seed.incident.revision));
	incident.BindInt64(5, seed.incident.detectedAt.time_since_epoch().count());
	incident.StepDone();

	Statement evidenceRow(database,
		"INSERT INTO evidence(incident_id,evidence_id,observed_at_ms,kind,metadata_json) "
		"VALUES(?1,?2,?3,'Failure',json_extract(?4,'$.incident.evidence[#-1]'))");
	evidenceRow.BindText(1, seed.incident.id);
	evidenceRow.BindText(2, evidence.id);
	evidenceRow.BindInt64(3, evidence.observedAt.time_since_epoch().count());
	evidenceRow.BindText(4, json);
	evidenceRow.StepDone();

	Statement accepted(database,
		"INSERT INTO accepted_events(event_id,incident_id,canonical_payload_hash,accepted_at_ms) "
		"VALUES(?1,?2,?3,?4)");
	accepted.BindText(1, seed.acceptedEventIds.back());
	accepted.BindText(2, seed.incident.id);
	accepted.BindText(3, eventHash);
	accepted.BindInt64(4, time);
	accepted.StepDone();

	Statement history(database,
		"INSERT INTO record_history(incident_id,record_version,committed_at_ms,canonical_record_json) "
		"VALUES(?1,?2,?3,?4)");
	history.BindText(1, seed.incident.id);
	history.BindInt64(2, version);
	history.BindInt64(3, time);
	history.BindText(4, json);
	history.StepDone();
}

p3::IncidentRecord InitializeFixture(const fs::path& databasePath, p3::Version recordVersion,
	const std::string& incidentId, const std::string& eventId, p3::UtcTime committedAt) {
	{
		p3::SqliteIncidentRepository repository(Configuration(databasePath, p3::SqliteOpenMode::InitializeNew));
	}
	const auto seed = MakeInitialRecord(incidentId, eventId, recordVersion, committedAt);
	Database database(databasePath, SQLITE_OPEN_READWRITE);
	EnableForeignKeys(database.Get());
	Exec(database.Get(), "BEGIN IMMEDIATE");
	try {
		InsertSeedRows(database.Get(), databasePath, seed, committedAt);
		Exec(database.Get(), "COMMIT");
	} catch (...) {
		sqlite3_exec(database.Get(), "ROLLBACK", nullptr, nullptr, nullptr);
		throw;
	}
	VerifyIntegrity(database.Get());
	database.Close();
	return seed;
}

std::string Canonical(const p3::IncidentRecord& record) {
	return codec::Encode(record);
}

struct RepositoryReadback final {
	p3::IncidentRecord current;
	std::vector<p3::IncidentRecord> history;
};

RepositoryReadback ReadBack(const fs::path& databasePath, const std::string& incidentId) {
	RepositoryReadback result{};
	{
		p3::SqliteIncidentRepository repository(Configuration(databasePath, p3::SqliteOpenMode::OpenExisting));
		auto loaded = repository.load(incidentId);
		const auto* current = std::get_if<p3::IncidentRecord>(&loaded);
		Require(current != nullptr, "OpenExisting load failed");
		result.current = *current;
		auto history = repository.history(0, 100);
		const auto* records = std::get_if<std::vector<p3::IncidentRecord>>(&history);
		Require(records != nullptr, "OpenExisting history failed");
		result.history = *records;
	}
	std::sort(result.history.begin(), result.history.end(), [](const auto& left, const auto& right) {
		return left.recordVersion < right.recordVersion;
	});
	return result;
}

void VerifyVersionStorage(sqlite3* database, const std::string& incidentId,
	const std::vector<p3::Version>& expectedVersions) {
	{
		Statement incident(database,
			"SELECT typeof(record_version),record_version FROM incidents WHERE incident_id=?1");
		incident.BindText(1, incidentId);
		Require(incident.StepRow(), "incidents row missing during exact version check");
		Require(SqlText(incident.Get(), 0) == "integer", "incidents.record_version is not SQLite INTEGER");
		const p3::Version actual = static_cast<p3::Version>(SqlInt64(incident.Get(), 1));
		Require(actual == expectedVersions.back(), "incidents.record_version differs from expected exact value");
		Require(!incident.StepRow(), "unexpected duplicate incidents row");
	}
	{
		Statement history(database,
			"SELECT typeof(record_version),record_version FROM record_history "
			"WHERE incident_id=?1 ORDER BY record_version");
		history.BindText(1, incidentId);
		std::vector<p3::Version> actual;
		while (history.StepRow()) {
			Require(SqlText(history.Get(), 0) == "integer", "record_history.record_version is not SQLite INTEGER");
			const sqlite3_int64 value = SqlInt64(history.Get(), 1);
			Require(value > 0, "record_history contains a non-positive record version");
			actual.push_back(static_cast<p3::Version>(value));
		}
		Require(actual == expectedVersions, "record_history versions differ from expected exact sequence");
	}
}

void VerifySeed(const fs::path& databasePath, const p3::IncidentRecord& seed, p3::UtcTime committedAt) {
	const auto readback = ReadBack(databasePath, seed.incident.id);
	Require(Canonical(readback.current) == Canonical(seed), "seed load differs from canonical fixture");
	Require(readback.history.size() == 1 && Canonical(readback.history.front()) == Canonical(seed),
		"seed history did not return exactly the synthetic starting record");
	Database database(databasePath, SQLITE_OPEN_READONLY);
	EnableForeignKeys(database.Get());
	VerifyVersionStorage(database.Get(), seed.incident.id, {seed.recordVersion});
	{
		Statement history(database.Get(),
			"SELECT committed_at_ms,canonical_record_json FROM record_history "
			"WHERE incident_id=?1 AND record_version=?2");
		history.BindText(1, seed.incident.id);
		history.BindInt64(2, static_cast<sqlite3_int64>(seed.recordVersion));
		Require(history.StepRow(), "synthetic seed history row missing");
		Require(SqlInt64(history.Get(), 0) == committedAt.time_since_epoch().count(),
			"synthetic seed commit time mismatch");
		Require(SqlText(history.Get(), 1) == Canonical(seed), "synthetic seed JSON mismatch");
		Require(!history.StepRow(), "duplicate synthetic seed history row");
	}
	VerifyIntegrity(database.Get());
	database.Close();
}

p3::IncidentRecord MakeAppendCandidate(const p3::IncidentRecord& old, const std::string& eventId,
	const std::string& evidenceId, p3::Version recordVersion) {
	Require(!old.acceptedEventIds.empty(), "cannot append to record without an accepted event");
	p3::Evidence evidence{evidenceId, Now(), p3::EvidenceKind::Failure,
		p3::Error{p3::ErrorCode::InvalidArgument, "synthetic W15 appended failure observation"}};
	const p3::IncidentEvent event{eventId, old.incident.id, old.incident.revision,
		evidence.observedAt, evidence};
	const auto transition = p3::IncidentStateMachine{}.apply(old, event);
	const auto* accepted = std::get_if<p3::Transition>(&transition);
	Require(accepted != nullptr, "IncidentStateMachine rejected synthetic AppendObservation: " +
		(std::get_if<p3::Error>(&transition) ? std::get<p3::Error>(transition).sanitizedMessage : "unknown result"));
	Require(accepted->reason == "AppendObservation" && accepted->to == old.incident.status,
		"state machine returned an unexpected observation transition");
	p3::IncidentRecord candidate = old;
	candidate.recordVersion = recordVersion;
	candidate.incident.revision = accepted->nextRevision;
	candidate.incident.status = accepted->to;
	candidate.incident.evidence.push_back(std::move(evidence));
	candidate.acceptedEventIds.push_back(eventId);
	return candidate;
}

void VerifyIncidentsRow(sqlite3* database, const fs::path& databasePath,
	const p3::IncidentRecord& current, p3::Version expectedVersion) {
	Statement incident(database,
		"SELECT incident_id,target_key,typeof(record_version),record_version,incident_revision,status,kind,"
		"detected_at_ms,closed_at_ms,unresolved_effects FROM incidents ORDER BY incident_id");
	Require(incident.StepRow(), "incidents row missing after reopen");
	Require(SqlText(incident.Get(), 0) == current.incident.id, "incident id mismatch after reopen");
	Require(SqlText(incident.Get(), 1) == databasePath.u8string(), "incident target key mismatch after reopen");
	Require(SqlText(incident.Get(), 2) == "integer", "incident record version storage class is not INTEGER");
	Require(static_cast<p3::Version>(SqlInt64(incident.Get(), 3)) == expectedVersion,
		"incident record version mismatch after reopen");
	Require(static_cast<p3::Version>(SqlInt64(incident.Get(), 4)) == current.incident.revision,
		"incident revision mismatch after reopen");
	Require(SqlText(incident.Get(), 5) == "Detected" && SqlText(incident.Get(), 6) == "Unknown",
		"incident status or kind mismatch after reopen");
	Require(SqlInt64(incident.Get(), 7) == current.incident.detectedAt.time_since_epoch().count(),
		"incident detected time mismatch after reopen");
	Require(sqlite3_column_type(incident.Get(), 8) == SQLITE_NULL, "unexpected closed_at_ms value");
	Require(SqlInt64(incident.Get(), 9) == 0, "unexpected unresolved effects");
	Require(!incident.StepRow(), "unexpected additional incidents row");
}

struct HistorySqlRow final {
	p3::Version version;
	sqlite3_int64 committedAt;
	std::string json;
};

std::vector<HistorySqlRow> ReadHistoryRows(sqlite3* database, const std::string& incidentId) {
	Statement history(database,
		"SELECT typeof(record_version),record_version,committed_at_ms,canonical_record_json "
		"FROM record_history WHERE incident_id=?1 ORDER BY record_version");
	history.BindText(1, incidentId);
	std::vector<HistorySqlRow> rows;
	while (history.StepRow()) {
		Require(SqlText(history.Get(), 0) == "integer", "record_history version storage class is not INTEGER");
		const sqlite3_int64 version = SqlInt64(history.Get(), 1);
		Require(version > 0, "record_history version is not positive");
		rows.push_back({static_cast<p3::Version>(version), SqlInt64(history.Get(), 2), SqlText(history.Get(), 3)});
	}
	return rows;
}

void VerifyAcceptedEvents(sqlite3* database, const p3::IncidentRecord& seed,
	const p3::IncidentRecord& current, p3::UtcTime currentCommittedAt) {
	Statement events(database,
		"SELECT event_id,incident_id,canonical_payload_hash,accepted_at_ms "
		"FROM accepted_events ORDER BY event_id");
	std::vector<std::tuple<std::string, std::string, std::string, sqlite3_int64>> actual;
	while (events.StepRow()) {
		actual.emplace_back(SqlText(events.Get(), 0), SqlText(events.Get(), 1),
			SqlText(events.Get(), 2), SqlInt64(events.Get(), 3));
	}
	std::vector<std::tuple<std::string, std::string, std::string, sqlite3_int64>> expected{
		{seed.acceptedEventIds.back(), seed.incident.id, HashRecord(Canonical(seed)),
			seed.incident.detectedAt.time_since_epoch().count()},
		{current.acceptedEventIds.back(), current.incident.id, HashRecord(Canonical(current)),
			currentCommittedAt.time_since_epoch().count()}};
	std::sort(expected.begin(), expected.end());
	Require(actual == expected, "accepted_events rows, hash, identity, or commit time mismatch");
}

void VerifyEvidence(sqlite3* database, const p3::IncidentRecord& current) {
	const std::string json = Canonical(current);
	Statement evidence(database,
		"SELECT evidence_id,observed_at_ms,kind,metadata_json,json_extract(?1,'$.incident.evidence[#-1]') "
		"FROM evidence WHERE incident_id=?2 ORDER BY evidence_id");
	evidence.BindText(1, json);
	evidence.BindText(2, current.incident.id);
	std::vector<std::string> ids;
	std::size_t appendedMatches = 0;
	while (evidence.StepRow()) {
		const std::string id = SqlText(evidence.Get(), 0);
		ids.push_back(id);
		const auto item = std::find_if(current.incident.evidence.begin(), current.incident.evidence.end(),
			[&](const p3::Evidence& candidate) { return candidate.id == id; });
		Require(item != current.incident.evidence.end(), "unexpected evidence row exists");
		Require(SqlInt64(evidence.Get(), 1) == item->observedAt.time_since_epoch().count(),
			"evidence observed_at_ms mismatch");
		Require(SqlText(evidence.Get(), 2) == "Failure", "evidence kind mismatch");
		if (id == current.incident.evidence.back().id) {
			Require(SqlText(evidence.Get(), 3) == SqlText(evidence.Get(), 4),
				"appended evidence metadata_json differs from canonical JSON evidence");
			++appendedMatches;
		} else {
			const std::string expectedMetadata = [&] {
				Statement metadata(database,
					"SELECT json_extract(?1,'$.incident.evidence[0]')");
				metadata.BindText(1, json);
				Require(metadata.StepRow(), "cannot read canonical seed evidence metadata");
				const std::string value = SqlText(metadata.Get(), 0);
				Require(!metadata.StepRow(), "canonical evidence extraction returned extra rows");
				return value;
			}();
			Require(SqlText(evidence.Get(), 3) == expectedMetadata,
				"seed evidence metadata_json differs from canonical JSON evidence");
		}
	}
	Require(ids.size() == current.incident.evidence.size(), "unexpected evidence row count");
	Require(appendedMatches == 1, "appended evidence did not persist exactly once");
}

void VerifySuccessfulState(const fs::path& databasePath, const p3::IncidentRecord& seed,
	const p3::IncidentRecord& candidate, const p3::SaveReceipt& receipt) {
	Require(receipt.incidentId == candidate.incident.id, "SaveReceipt incident id mismatch");
	Require(receipt.recordVersion == candidate.recordVersion, "SaveReceipt record version mismatch");
	const auto readback = ReadBack(databasePath, candidate.incident.id);
	Require(Canonical(readback.current) == Canonical(candidate), "reopened load differs from saved candidate");
	Require(readback.history.size() == 2, "reopened history does not contain exactly two fixture records");
	Require(Canonical(readback.history[0]) == Canonical(seed), "original history snapshot changed");
	Require(Canonical(readback.history[1]) == Canonical(candidate), "new history snapshot differs from candidate");

	Database database(databasePath, SQLITE_OPEN_READONLY);
	EnableForeignKeys(database.Get());
	VerifyIntegrity(database.Get());
	VerifyIncidentsRow(database.Get(), databasePath, candidate, candidate.recordVersion);
	VerifyVersionStorage(database.Get(), candidate.incident.id, {seed.recordVersion, candidate.recordVersion});
	const auto historyRows = ReadHistoryRows(database.Get(), candidate.incident.id);
	Require(historyRows.size() == 2, "record_history does not have exactly two rows");
	Require(historyRows[0].version == seed.recordVersion &&
		historyRows[0].committedAt == seed.incident.detectedAt.time_since_epoch().count() &&
		historyRows[0].json == Canonical(seed), "original record_history row changed");
	Require(historyRows[1].version == candidate.recordVersion &&
		historyRows[1].committedAt == receipt.committedAt.time_since_epoch().count() &&
		historyRows[1].json == Canonical(candidate), "receipt does not match persisted record_history row");
	VerifyAcceptedEvents(database.Get(), seed, candidate, receipt.committedAt);
	VerifyEvidence(database.Get(), candidate);
	{
		Statement claims(database.Get(), "SELECT COUNT(*) FROM dispatch_claims");
		Require(claims.StepRow() && SqlInt64(claims.Get(), 0) == 0,
			"unexpected dispatch_claims row exists");
		Require(!claims.StepRow(), "dispatch_claims count returned extra rows");
	}
	database.Close();
}

struct SuccessfulAppend final {
	p3::IncidentRecord candidate;
	p3::SaveReceipt receipt;
};

SuccessfulAppend SaveAppendAndVerify(const fs::path& databasePath, const p3::IncidentRecord& old,
	const std::string& runId, const std::string& caseName, p3::Version recordVersion) {
	const std::string eventId = "w15-" + runId + "-" + caseName + "-event-" + std::to_string(recordVersion);
	const std::string evidenceId = "w15-" + runId + "-" + caseName + "-evidence-" + std::to_string(recordVersion);
	auto candidate = MakeAppendCandidate(old, eventId, evidenceId, recordVersion);
	std::optional<p3::SaveReceipt> receipt;
	{
		p3::SqliteIncidentRepository repository(Configuration(databasePath, p3::SqliteOpenMode::OpenExisting));
		auto saved = repository.save(candidate, old.recordVersion);
		const auto* value = std::get_if<p3::SaveReceipt>(&saved);
		Require(value != nullptr, "expected successful save, got ErrorCode::" +
			(std::get_if<p3::Error>(&saved) ? ErrorCodeName(std::get<p3::Error>(saved).code) : "unknown") +
			(std::get_if<p3::Error>(&saved) ? " message=" + std::get<p3::Error>(saved).sanitizedMessage : ""));
		receipt = *value;
	}
	Require(receipt.has_value(), "successful save did not return exactly one receipt");
	VerifySuccessfulState(databasePath, old, candidate, *receipt);
	std::cout << "SUCCESSFUL_APPEND expected_record_version=" << recordVersion
		<< " actual_record_version=" << receipt->recordVersion << " committed_at_ms="
		<< receipt->committedAt.time_since_epoch().count() << " receipt_count=1 reopened=1"
		<< " load=match history=match sql_integer=exact quick_check=ok foreign_key_check=0\n";
	return {std::move(candidate), *receipt};
}

void VerifyNoWriteAfterReopen(const fs::path& databasePath, const p3::IncidentRecord& expectedCurrent,
	const std::vector<p3::IncidentRecord>& expectedHistory, const std::vector<p3::Version>& expectedVersions,
	const LogicalSnapshot& before) {
	const auto readback = ReadBack(databasePath, expectedCurrent.incident.id);
	Require(Canonical(readback.current) == Canonical(expectedCurrent),
		"reopened load changed after rejected save");
	Require(readback.history.size() == expectedHistory.size(), "reopened history size changed after rejection");
	for (std::size_t index = 0; index < expectedHistory.size(); ++index) {
		Require(Canonical(readback.history[index]) == Canonical(expectedHistory[index]),
			"reopened history content changed after rejected save");
	}
	const LogicalSnapshot after = CaptureSnapshot(databasePath);
	Require(after == before, "logical database schema or table values/types changed after rejected save");
	Database database(databasePath, SQLITE_OPEN_READONLY);
	EnableForeignKeys(database.Get());
	VerifyIntegrity(database.Get());
	VerifyVersionStorage(database.Get(), expectedCurrent.incident.id, expectedVersions);
	{
		Statement claims(database.Get(), "SELECT COUNT(*) FROM dispatch_claims");
		Require(claims.StepRow() && SqlInt64(claims.Get(), 0) == 0,
			"dispatch_claims changed after rejected save");
		Require(!claims.StepRow(), "dispatch_claims count returned extra rows");
	}
	database.Close();
}

void VerifyRejectedAppend(const fs::path& databasePath, const p3::IncidentRecord& current,
	const std::string& runId, const std::string& caseName, p3::Version expectedRecordVersion,
	p3::Version candidateRecordVersion, p3::ErrorCode expectedCode, const char* expectedMessage) {
	const auto beforeReadback = ReadBack(databasePath, current.incident.id);
	Require(Canonical(beforeReadback.current) == Canonical(current), "pre-rejection load differs from expected current record");
	Require(!beforeReadback.history.empty() && Canonical(beforeReadback.history.back()) == Canonical(current),
		"pre-rejection history does not end with the expected current record");
	std::vector<p3::Version> expectedVersions;
	for (const auto& record : beforeReadback.history) expectedVersions.push_back(record.recordVersion);
	const LogicalSnapshot before = CaptureSnapshot(databasePath);
	const std::string eventId = "w15-" + runId + "-" + caseName + "-rejected-event";
	const std::string evidenceId = "w15-" + runId + "-" + caseName + "-rejected-evidence";
	const auto candidate = MakeAppendCandidate(current, eventId, evidenceId, candidateRecordVersion);
	Require(candidate.acceptedEventIds.back() == eventId && candidate.incident.evidence.back().id == evidenceId,
		"rejected append identifiers are not the unique requested values");
	Require(candidate.incident.revision < 1000, "incident.revision is not kept far from its limit");

	std::size_t receiptCount = 0;
	std::optional<p3::Error> actualError;
	{
		p3::SqliteIncidentRepository repository(Configuration(databasePath, p3::SqliteOpenMode::OpenExisting));
		auto result = repository.save(candidate, expectedRecordVersion);
		if (const auto* receipt = std::get_if<p3::SaveReceipt>(&result)) {
			++receiptCount;
			std::cout << "UNEXPECTED_RECEIPT incident=" << receipt->incidentId
				<< " record_version=" << receipt->recordVersion << '\n';
		} else if (const auto* error = std::get_if<p3::Error>(&result)) {
			actualError = *error;
		} else {
			throw std::runtime_error("save returned an unknown result alternative");
		}
	}

	const std::string actualCode = actualError ? ErrorCodeName(actualError->code) : "SaveReceipt";
	const std::string actualMessage = actualError ? actualError->sanitizedMessage : "";
	std::cout << "REJECTION expected_code=" << ErrorCodeName(expectedCode)
		<< " actual_code=" << actualCode << " expected_message=\"" << expectedMessage
		<< "\" actual_message=\"" << actualMessage << "\" expected_record_version="
		<< candidateRecordVersion << " expected_record_version_argument=" << expectedRecordVersion
		<< " receipt_count=" << receiptCount << "\n";
	Require(actualError.has_value(), "rejected save returned a SaveReceipt");
	Require(actualError->code == expectedCode, "rejected save returned the wrong ErrorCode");
	Require(actualError->sanitizedMessage == expectedMessage, "rejected save returned the wrong sanitizedMessage");

	VerifyNoWriteAfterReopen(databasePath, current, beforeReadback.history, expectedVersions, before);
	std::cout << "REOPENED_REJECTION load=match history=match logical_snapshot=identical"
		<< " rejected_event_absent=1 rejected_evidence_absent=1 extra_history_absent=1"
		<< " dispatch_claims=0 quick_check=ok foreign_key_check=0\n";
}

p3::Version MaxSqliteVersion() {
	return static_cast<p3::Version>((std::numeric_limits<sqlite3_int64>::max)());
}

p3::Version MaxUnsignedVersion() {
	return (std::numeric_limits<p3::Version>::max)();
}

void RunCase(const std::string& caseName) {
	const std::string runId = NewRunId();
	TemporaryDirectory temporary(runId, caseName);
	const fs::path databasePath = temporary.Path() / "incident.sqlite";
	const std::string incidentId = "w15-" + runId + "-" + caseName + "-incident";
	const std::string seedEventId = "w15-" + runId + "-" + caseName + "-seed-event";
	const p3::Version maximum = MaxSqliteVersion();
	const p3::Version unsignedMaximum = MaxUnsignedVersion();
	Require(maximum < unsignedMaximum, "SQLite maximum is not below unsigned Version maximum");
	const p3::Version initialVersion = caseName == "reject_wrapped_zero" ? 1 : maximum - 1;
	const auto seedTime = Now();
	const auto seed = InitializeFixture(databasePath, initialVersion, incidentId, seedEventId, seedTime);
	VerifySeed(databasePath, seed, seedTime);
	std::cout << "FIXTURE case=" << caseName << " seed_record_version=" << seed.recordVersion
		<< " sqlite_max=" << maximum << " unsigned_max=" << unsignedMaximum
		<< " seed_incident_revision=" << seed.incident.revision
		<< " opened_existing=1 load=match history=match sql_integer=exact\n";

	if (caseName == "max_valid") {
		Require(maximum - 1 < maximum, "invalid M-1 fixture version");
		const auto saved = SaveAppendAndVerify(databasePath, seed, runId, caseName, maximum);
		Require(saved.candidate.recordVersion == maximum, "max_valid did not target M");
		std::cout << "BOUNDARY expected=M actual=" << saved.receipt.recordVersion
			<< " previous_version=" << seed.recordVersion << " reopened=1\n";
	} else if (caseName == "reject_increment") {
		Require(maximum < unsignedMaximum, "cannot represent M+1 in Version");
		const p3::Version nextVersion = maximum + static_cast<p3::Version>(1);
		const auto saved = SaveAppendAndVerify(databasePath, seed, runId, caseName, maximum);
		Require(saved.candidate.recordVersion == maximum, "increment setup did not persist M");
		const auto rejectedCurrent = saved.candidate;
		VerifyRejectedAppend(databasePath, rejectedCurrent, runId, caseName, maximum, nextVersion,
			p3::ErrorCode::Conflict, kOverflowMessage);
		std::cout << "BOUNDARY expected_rejected_version=M+1 actual_request=" << nextVersion
			<< " stored_M=" << rejectedCurrent.recordVersion << " prior_success_receipt=1"
			<< " rejected_attempt_receipt_count=0 reopened=1\n";
	} else if (caseName == "reject_wrapped_zero") {
		const auto candidate = MakeAppendCandidate(seed,
			"w15-" + runId + "-" + caseName + "-rejected-event",
			"w15-" + runId + "-" + caseName + "-rejected-evidence", 0);
		const auto transitionRevision = candidate.incident.revision;
		Require(transitionRevision == seed.incident.revision + 1,
			"wrapped-zero request does not contain a valid AppendObservation transition");
		Require(candidate.recordVersion == 0, "wrapped-zero request must pass recordVersion zero explicitly");
		VerifyRejectedAppend(databasePath, seed, runId, caseName, unsignedMaximum, 0,
			p3::ErrorCode::Conflict, kBadIdentityMessage);
		std::cout << "BOUNDARY expected_record_version=0 actual_request=0 expected_record_version_argument=U"
			<< " actual_argument=" << unsignedMaximum << " U_plus_one_computed=0"
			<< " sqlite_stored_U_claim=0 reopened=1\n";
	} else {
		throw std::runtime_error("unsupported W15 case: " + caseName);
	}

	temporary.Remove();
	std::cout << "RS24_W15_PASS case=" << caseName << " run=" << runId << " reopened=1\n";
}

} // namespace

int main(int argc, char** argv) {
	if (argc != 3 || std::string(argv[1]) != "--case") {
		std::cerr << "usage: rs24_w15_version_overflow_tests --case <max_valid|reject_increment|reject_wrapped_zero>\n";
		return 2;
	}
	const std::string caseName(argv[2]);
	if (caseName != "max_valid" && caseName != "reject_increment" && caseName != "reject_wrapped_zero") {
		std::cerr << "unknown W15 case: " << caseName << '\n';
		return 2;
	}
	try {
		RunCase(caseName);
		return 0;
	} catch (const std::exception& error) {
		std::cerr << "FAIL RS24_W15_" << caseName << ": " << error.what() << '\n';
		return 1;
	}
}
