#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <sqlite3.h>

#include "IncidentJsonCodecInternal.h"
#include "p3_draft.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <initializer_list>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace fs = std::filesystem;
namespace p3 = rivive::p3_draft;
namespace codec = rivive::rs24::incident_codec_detail;

namespace {

using SqlRow = std::vector<std::pair<int, std::string>>;

void Require(bool condition, const std::string& message) {
	if (!condition) throw std::runtime_error(message);
}

std::string SqliteMessage(sqlite3* db, int result) {
	std::ostringstream text;
	text << "SQLite error " << result << ": "
		 << (db ? sqlite3_errmsg(db) : sqlite3_errstr(result));
	return text.str();
}

void CheckSqlite(int result, sqlite3* db, const char* operation) {
	if (result != SQLITE_OK) throw std::runtime_error(std::string(operation) + ": " + SqliteMessage(db, result));
}

std::string NewRunId() {
	std::random_device source;
	std::ostringstream text;
	text << std::hex << std::setfill('0');
	for (int index = 0; index < 4; ++index) text << std::setw(8) << static_cast<std::uint32_t>(source());
	return text.str();
}

p3::UtcTime At(std::int64_t milliseconds) {
	return p3::UtcTime(std::chrono::milliseconds(milliseconds));
}



std::string SqlLiteral(const std::string& value) {
	std::string result = "'";
	for (const char character : value) {
		result.push_back(character);
		if (character == '\'') result.push_back('\'');
	}
	result.push_back('\'');
	return result;
}

class TemporaryDirectory final {
public:
	explicit TemporaryDirectory(const std::string& label) {
		path_ = fs::temp_directory_path() / ("RS24_W10_" + label + "_" + NewRunId());
		std::error_code error;
		if (!fs::create_directory(path_, error)) {
			if (error) throw fs::filesystem_error("create W10-owned directory", path_, error);
			throw std::runtime_error("W10 temporary directory already exists: " + path_.u8string());
		}
	}

	~TemporaryDirectory() {
		if (!removed_) std::cerr << "PRESERVED_TEST_DIRECTORY=" << path_.u8string() << '\n';
	}

	TemporaryDirectory(const TemporaryDirectory&) = delete;
	TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;

	fs::path DatabasePath(const char* name) const { return path_ / name; }

	void Remove() {
		std::error_code error;
		fs::remove_all(path_, error);
		if (error) throw fs::filesystem_error("remove W10-owned directory", path_, error);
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
			const std::string detail = SqliteMessage(database_, result);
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
		const int result = sqlite3_close(database_);
		CheckSqlite(result, database_, "SQLite close");
		database_ = nullptr;
	}

private:
	sqlite3* database_ = nullptr;
};

class Statement final {
public:
	Statement(sqlite3* db, const std::string& sql) : db_(db), sql_(sql) {
		const int result = sqlite3_prepare_v2(db_, sql_.c_str(), -1, &statement_, nullptr);
		if (result != SQLITE_OK) {
			const std::string detail = SqliteMessage(db_, result);
			if (statement_) sqlite3_finalize(statement_);
			statement_ = nullptr;
			throw std::runtime_error("SQLite prepare failed: " + detail + " SQL=" + sql_);
		}
	}

	~Statement() {
		if (statement_) sqlite3_finalize(statement_);
	}

	Statement(const Statement&) = delete;
	Statement& operator=(const Statement&) = delete;

	sqlite3_stmt* Get() const noexcept { return statement_; }

	int Finalize() noexcept {
		auto* current = statement_;
		statement_ = nullptr;
		return current ? sqlite3_finalize(current) : SQLITE_OK;
	}
	void Finish() {
		CheckSqlite(Finalize(), db_, "SQLite finalize");
	}

private:
	sqlite3* db_;
	std::string sql_;
	sqlite3_stmt* statement_ = nullptr;
};

void Exec(sqlite3* db, const std::string& sql) {
	char* error = nullptr;
	const int result = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error);
	const std::string detail = error ? error : SqliteMessage(db, result);
	sqlite3_free(error);
	if (result != SQLITE_OK) throw std::runtime_error("SQLite exec failed: " + detail + " SQL=" + sql);
}

SqlRow ReadCurrentRow(sqlite3_stmt* statement) {
	SqlRow row;
	const int columns = sqlite3_column_count(statement);
	row.reserve(static_cast<std::size_t>(columns));
	for (int index = 0; index < columns; ++index) {
		const int type = sqlite3_column_type(statement, index);
		std::string value;
		switch (type) {
		case SQLITE_INTEGER:
			value = std::to_string(sqlite3_column_int64(statement, index));
			break;
		case SQLITE_FLOAT: {
			const double number = sqlite3_column_double(statement, index);
			std::uint64_t bits = 0;
			static_assert(sizeof(bits) == sizeof(number), "SQLite REAL must be represented by 64 bits");
			std::memcpy(&bits, &number, sizeof(bits));
			value.assign(reinterpret_cast<const char*>(&bits), sizeof(bits));
			break;
		}
		case SQLITE_TEXT: {
			const auto* bytes = sqlite3_column_text(statement, index);
			const int length = sqlite3_column_bytes(statement, index);
			Require(length >= 0 && (length == 0 || bytes != nullptr), "invalid SQLite TEXT cell");
			if (length > 0) value.assign(reinterpret_cast<const char*>(bytes), static_cast<std::size_t>(length));
			break;
		}
		case SQLITE_BLOB: {
			const auto* bytes = sqlite3_column_blob(statement, index);
			const int length = sqlite3_column_bytes(statement, index);
			Require(length >= 0 && (length == 0 || bytes != nullptr), "invalid SQLite BLOB cell");
			if (length > 0) value.assign(static_cast<const char*>(bytes), static_cast<std::size_t>(length));
			break;
		}
		case SQLITE_NULL:
			break;
		default:
			throw std::runtime_error("unexpected SQLite storage class");
		}
		row.emplace_back(type, std::move(value));
	}
	return row;
}



std::vector<SqlRow> QueryRows(sqlite3* db, const std::string& sql) {
	Statement statement(db, sql);
	std::vector<SqlRow> rows;
	int result = SQLITE_OK;
	while ((result = sqlite3_step(statement.Get())) == SQLITE_ROW) rows.push_back(ReadCurrentRow(statement.Get()));
	if (result != SQLITE_DONE) throw std::runtime_error("SQLite step failed: " + SqliteMessage(db, result) + " SQL=" + sql);
	statement.Finish();
	return rows;
}

struct TableSnapshot {
	std::string name;
	std::vector<SqlRow> rows;
};

struct DatabaseSnapshot {
	std::vector<SqlRow> schema;
	std::vector<SqlRow> identity;
	std::vector<TableSnapshot> tables;
};

bool SameSnapshot(const DatabaseSnapshot& left, const DatabaseSnapshot& right) {
	if (left.schema != right.schema || left.identity != right.identity || left.tables.size() != right.tables.size()) return false;
	for (std::size_t index = 0; index < left.tables.size(); ++index) {
		if (left.tables[index].name != right.tables[index].name ||
			left.tables[index].rows != right.tables[index].rows) return false;
	}
	return true;
}

void CheckIntegrity(sqlite3* db) {
	Statement quick(db, "PRAGMA main.quick_check;");
	Require(sqlite3_step(quick.Get()) == SQLITE_ROW, "PRAGMA quick_check did not return a row");
	const auto* result = sqlite3_column_text(quick.Get(), 0);
	Require(result && std::string(reinterpret_cast<const char*>(result)) == "ok", "PRAGMA quick_check was not ok");
	Require(sqlite3_step(quick.Get()) == SQLITE_DONE, "PRAGMA quick_check returned extra rows");
	quick.Finish();

	Statement foreignKeys(db, "PRAGMA main.foreign_key_check;");
	Require(sqlite3_step(foreignKeys.Get()) == SQLITE_DONE, "PRAGMA foreign_key_check returned violations or failed");
	foreignKeys.Finish();
}

std::string SqlIdentifier(const std::string& value) {
	std::string escaped = "\"";
	for (const char character : value) {
		escaped.push_back(character);
		if (character == '"') escaped.push_back('"');
	}
	escaped.push_back('"');
	return escaped;
}

DatabaseSnapshot SnapshotOn(sqlite3* db) {
	CheckIntegrity(db);
	DatabaseSnapshot snapshot;
	snapshot.schema = QueryRows(db,
		"SELECT type,name,tbl_name,rootpage,sql FROM main.sqlite_schema ORDER BY type,name,tbl_name;");
	snapshot.identity = QueryRows(db,
		"SELECT application_id,user_version,journal_mode FROM pragma_application_id,pragma_user_version,pragma_journal_mode;");
	const auto tables = QueryRows(db, "SELECT name FROM main.sqlite_schema WHERE type='table' ORDER BY name;");
	for (const auto& table : tables) {
		Require(table.size() == 1 && table.front().first == SQLITE_TEXT, "invalid table name");
		const auto& name = table.front().second;
		const auto columns = QueryRows(db, "PRAGMA main.table_info(" + SqlLiteral(name) + ");");
		std::vector<std::pair<int, std::string>> keys;
		std::vector<std::string> allColumns;
		for (const auto& column : columns) {
			Require(column.size() >= 6 && column[1].first == SQLITE_TEXT && column[5].first == SQLITE_INTEGER,
				"invalid table_info");
			allColumns.push_back(column[1].second);
			const int key = std::stoi(column[5].second);
			if (key > 0) keys.emplace_back(key, column[1].second);
		}
		Require(!allColumns.empty(), "table has no readable columns");
		std::sort(keys.begin(), keys.end());
		std::string order;
		const auto addColumn = [&](const std::string& col) {
			if (!order.empty()) order += ",";
			order += SqlIdentifier(col) + " COLLATE BINARY";
		};
		for (const auto& key : keys) addColumn(key.second);
		for (const auto& col : allColumns) addColumn(col);
		snapshot.tables.push_back({name, QueryRows(db, "SELECT * FROM main." + SqlIdentifier(name) + " ORDER BY " + order)});
	}
	return snapshot;
}

DatabaseSnapshot CaptureSnapshot(const fs::path& path) {
	Database database(path, SQLITE_OPEN_READONLY);
	const auto snapshot = SnapshotOn(database.Get());
	database.Close();
	return snapshot;
}

void VerifyIdentical(const DatabaseSnapshot& expected, const DatabaseSnapshot& current, const char* phase) {
	Require(SameSnapshot(expected, current), std::string(phase) + ": persisted schema/typed rows differ");
	std::cout << phase << " schema_equal=1 typed_rows_equal=1 quick_check=ok foreign_key_check=0 tables="
		<< current.tables.size() << '\n';
}

std::wstring NormalizePath(const std::string& utf8) {
	const fs::path absolute = fs::absolute(fs::u8path(utf8)).lexically_normal();
	return absolute.wstring();
}

bool SameWindowsPath(const std::wstring& left, const std::wstring& right) noexcept {
	return _wcsicmp(left.c_str(), right.c_str()) == 0;
}

std::wstring g_targetDatabase;
sqlite3* g_capturedWriter = nullptr;
int g_matchingConnections = 0;
bool g_extensionError = false;

int CaptureWriter(sqlite3* db, char** errorMessage, const sqlite3_api_routines*) noexcept {
	try {
		const char* filename = sqlite3_db_filename(db, "main");
		if (!filename || filename[0] == '\0' || std::string(filename) == ":memory:") return SQLITE_OK;
		if (!SameWindowsPath(NormalizePath(filename), g_targetDatabase)) return SQLITE_OK;
		++g_matchingConnections;
		if (g_matchingConnections != 1) {
			g_extensionError = true;
			if (errorMessage) *errorMessage = sqlite3_mprintf("W10 expected exactly one matching database connection");
			return SQLITE_ERROR;
		}
		g_capturedWriter = db;
		return SQLITE_OK;
	} catch (...) {
		g_extensionError = true;
		if (errorMessage) *errorMessage = sqlite3_mprintf("W10 could not match the target database path");
		return SQLITE_ERROR;
	}
}

class AutoExtension final {
public:
	explicit AutoExtension(const fs::path& path) {
		Require(g_capturedWriter == nullptr && g_matchingConnections == 0 && !g_extensionError,
			"auto-extension capture state was not clear");
		g_targetDatabase = NormalizePath(path.u8string());
		if (sqlite3_auto_extension(reinterpret_cast<void(*)(void)>(CaptureWriter)) != SQLITE_OK) {
			g_targetDatabase.clear();
			throw std::runtime_error("sqlite3_auto_extension registration failed");
		}
		registered_ = true;
	}

	~AutoExtension() {
		if (registered_) sqlite3_cancel_auto_extension(reinterpret_cast<void(*)(void)>(CaptureWriter));
		g_targetDatabase.clear();
		g_capturedWriter = nullptr;
		g_matchingConnections = 0;
		g_extensionError = false;
	}

	AutoExtension(const AutoExtension&) = delete;
	AutoExtension& operator=(const AutoExtension&) = delete;

	sqlite3* Writer() const {
		Require(!registered_, "auto-extension must be cancelled before using the writer");
		Require(!g_extensionError && g_matchingConnections == 1 && g_capturedWriter != nullptr,
			"auto-extension did not capture exactly one target writer");
		return g_capturedWriter;
	}

	void Cancel() {
		Require(registered_, "auto-extension was not registered");
		Require(sqlite3_cancel_auto_extension(reinterpret_cast<void(*)(void)>(CaptureWriter)) == 1,
			"sqlite3_cancel_auto_extension did not remove the W10 initializer");
		registered_ = false;
	}

private:
	bool registered_ = false;
};

struct Observation {
	std::vector<std::string> events;
	int rollbackCount = 0;
	int commitCount = 0;
	bool callbackFailed = false;
};

int TraceCallback(unsigned event, void* context, void*, void* detail) noexcept {
	if (event != SQLITE_TRACE_STMT || !context || !detail) return 0;
	auto* observation = static_cast<Observation*>(context);
	try {
		observation->events.emplace_back("TRACE:" + std::string(static_cast<const char*>(detail)));
	} catch (...) {
		observation->callbackFailed = true;
	}
	return 0;
}

void UpdateCallback(void* context, int operation, const char* database, const char* table, sqlite3_int64 rowid) noexcept {
	auto* observation = static_cast<Observation*>(context);
	if (!observation) return;
	try {
		std::ostringstream event;
		event << "WRITE:" << (database ? database : "") << ':' << (table ? table : "")
			  << ':' << operation << ':' << rowid;
		observation->events.push_back(event.str());
	} catch (...) {
		observation->callbackFailed = true;
	}
}

void RollbackCallback(void* context) noexcept {
	auto* observation = static_cast<Observation*>(context);
	if (observation) {
		++observation->rollbackCount;
		try { observation->events.emplace_back("HOOK:ROLLBACK"); }
		catch (...) { observation->callbackFailed = true; }
	}
}

int CommitCallback(void* context) noexcept {
	auto* observation = static_cast<Observation*>(context);
	if (observation) {
		++observation->commitCount;
		try { observation->events.emplace_back("HOOK:COMMIT"); }
		catch (...) { observation->callbackFailed = true; }
	}
	return 0;
}

class ObservationHooks final {
public:
	ObservationHooks(sqlite3* db, Observation& observation) : db_(db) {
		CheckSqlite(sqlite3_trace_v2(db_, SQLITE_TRACE_STMT, TraceCallback, &observation), db_, "register trace hook");
		sqlite3_update_hook(db_, UpdateCallback, &observation);
		sqlite3_rollback_hook(db_, RollbackCallback, &observation);
		sqlite3_commit_hook(db_, CommitCallback, &observation);
		active_ = true;
	}

	~ObservationHooks() noexcept {
		if (active_) (void)Detach();
	}

	ObservationHooks(const ObservationHooks&) = delete;
	ObservationHooks& operator=(const ObservationHooks&) = delete;

	void Stop() {
		if (!active_) return;
		CheckSqlite(Detach(), db_, "remove trace hook");
	}

private:
	int Detach() noexcept {
		const int result = sqlite3_trace_v2(db_, 0, nullptr, nullptr);
		sqlite3_update_hook(db_, nullptr, nullptr);
		sqlite3_rollback_hook(db_, nullptr, nullptr);
		sqlite3_commit_hook(db_, nullptr, nullptr);
		active_ = false;
		return result;
	}
	sqlite3* db_;
	bool active_ = false;
};

void CalibrateConstraint() {
	TemporaryDirectory directory("calibration");
	Database database(directory.DatabasePath("calibration.sqlite"), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
	sqlite3* db = database.Get();
	CheckSqlite(sqlite3_busy_timeout(db, 2000), db, "calibration busy_timeout");
	Exec(db, "PRAGMA foreign_keys=ON;");
	Require(QueryRows(db, "PRAGMA journal_mode=WAL;") == std::vector<SqlRow>{{{SQLITE_TEXT, "wal"}}},
		"calibration WAL unavailable");
	Exec(db, "PRAGMA synchronous=FULL;");
	Exec(db, "CREATE TABLE w10_calibration_source(k INTEGER PRIMARY KEY);");
	Exec(db, "CREATE TEMP TABLE w10_guard(k INTEGER PRIMARY KEY);");
	Exec(db, "INSERT INTO w10_guard(k) VALUES(1);");
	Exec(db, "CREATE TEMP TRIGGER w10_calibration_trigger AFTER INSERT ON main.w10_calibration_source "
		"WHEN NEW.k=2 BEGIN INSERT OR FAIL INTO w10_guard(k) VALUES(1); END;");
	Exec(db, "BEGIN IMMEDIATE;");
	Exec(db, "INSERT INTO w10_calibration_source(k) VALUES(1);");
	Statement failing(db, "INSERT INTO w10_calibration_source(k) VALUES(2);");
	const int step = sqlite3_step(failing.Get());
	const int extended = sqlite3_extended_errcode(db); // immediately after sqlite3_step
	const int finish = failing.Finalize();
	std::cout << "CALIBRATION step=" << step << " extended=" << extended << " finalize=" << finish << '\n';
	Require((step & 0xff) == SQLITE_CONSTRAINT && (finish & 0xff) == SQLITE_CONSTRAINT,
		"calibration did not encounter a SQLite constraint");
	Require(extended == SQLITE_CONSTRAINT_PRIMARYKEY && extended == 1555,
		"calibration extended error was not SQLITE_CONSTRAINT_PRIMARYKEY (1555)");
	Require(sqlite3_get_autocommit(db) == 0, "OR FAIL did not leave calibration transaction open");
	const auto visible = QueryRows(db, "SELECT k FROM main.w10_calibration_source ORDER BY k;");
	Require(visible == std::vector<SqlRow>{{{SQLITE_INTEGER, "1"}}, {{SQLITE_INTEGER, "2"}}},
		"calibration earlier successful insert or trigger-source row missing before rollback");
	Exec(db, "ROLLBACK;"); // calibration ONLY
	Require(sqlite3_get_autocommit(db) != 0, "calibration rollback left a transaction open");
	Require(QueryRows(db, "SELECT k FROM main.w10_calibration_source ORDER BY k;").empty(),
		"calibration rollback did not remove earlier writes");
	CheckIntegrity(db);
	database.Close();
	directory.Remove();
	std::cout << "CALIBRATION earlier_write_visible=1 trigger_source_visible=1 rollback=1 cleanup=1\n";
}

std::string Lower(std::string value) {
	std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
		return static_cast<char>(std::tolower(character));
	});
	return value;
}

std::size_t FindEvent(const Observation& observation, const std::string& fragment, std::size_t from = 0) {
	const std::string needle = Lower(fragment);
	for (std::size_t index = from; index < observation.events.size(); ++index) {
		if (Lower(observation.events[index]).find(needle) != std::string::npos) return index;
	}
	throw std::runtime_error("required observation event missing: " + fragment);
}

void RequireOrdered(const Observation& observation, std::initializer_list<const char*> fragments) {
	std::size_t next = 0;
	for (const auto* fragment : fragments) next = FindEvent(observation, fragment, next) + 1;
}

void PrintEvents(const Observation& observation) {
	for (const auto& event : observation.events) std::cout << "OBS " << event << '\n';
}

p3::BookingRequest BookingRequest(const std::string& id, std::int64_t start, std::int64_t end,
								  const std::string& label) {
	return {id, "room-w10", {At(start), At(end)}, label};
}

p3::BookingCreateResult RequireBookingResult(const p3::Result<p3::BookingCreateResult>& result,
											  const char* context) {
	Require(std::holds_alternative<p3::BookingCreateResult>(result), std::string(context) + " did not return a booking");
	return std::get<p3::BookingCreateResult>(result);
}

p3::BookingSnapshot RequireBookingSnapshot(const p3::Result<p3::BookingSnapshot>& result, const char* context) {
	Require(std::holds_alternative<p3::BookingSnapshot>(result), std::string(context) + " snapshot failed");
	return std::get<p3::BookingSnapshot>(result);
}

bool SameBooking(const p3::Booking& left, const p3::Booking& right) {
	return left.id == right.id && left.roomId == right.roomId &&
		left.interval.start == right.interval.start && left.interval.end == right.interval.end &&
		left.syntheticLabel == right.syntheticLabel && left.createdAt == right.createdAt && left.version == right.version;
}

bool SameBookings(p3::BookingSnapshot left, p3::BookingSnapshot right) {
	if (left.revision != right.revision || left.bookings.size() != right.bookings.size()) return false;
	const auto byId = [](const auto& a, const auto& b) { return a.id < b.id; };
	std::sort(left.bookings.begin(), left.bookings.end(), byId);
	std::sort(right.bookings.begin(), right.bookings.end(), byId);
	for (std::size_t index = 0; index < left.bookings.size(); ++index)
		if (!SameBooking(left.bookings[index], right.bookings[index])) return false;
	return true;
}

void CreateBookingStore(const fs::path& path, const std::string& oldId) {
	const std::string databasePath = path.u8string();
	{
		p3::SqliteBookingRepository repository({databasePath, std::chrono::milliseconds(2000), p3::SqliteOpenMode::InitializeNew});
	}
	{
		Database rooms(path, SQLITE_OPEN_READWRITE);
		Exec(rooms.Get(), "PRAGMA foreign_keys=ON;");
		Exec(rooms.Get(), "INSERT INTO rooms(id,name) VALUES('room-w10','Synthetic W10 room');");
		rooms.Close();
	}
	{
		p3::SqliteBookingRepository repository({databasePath, std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		const auto old = RequireBookingResult(repository.createIfAvailable(BookingRequest(oldId, 1000, 2000, "prior"), At(500)),
											   "initial booking");
		Require(old.created && old.booking.version == 1, "initial booking did not create revision 1");
	}
}

void InstallBookingTrigger(sqlite3* db, const std::string& candidateId) {
	Exec(db, "CREATE TEMP TABLE w10_guard(k INTEGER PRIMARY KEY);");
	Exec(db, "INSERT INTO w10_guard(k) VALUES(1);");
	Exec(db, "CREATE TEMP TRIGGER w10_booking_constraint AFTER INSERT ON main.bookings WHEN NEW.request_id=" +
		SqlLiteral(candidateId) + " BEGIN INSERT OR FAIL INTO w10_guard(k) VALUES(1); END;");
}

void RequireBookingTrace(const Observation& observation) {
	Require(!observation.callbackFailed, "an observation callback could not record all events");
	RequireOrdered(observation, {"TRACE:BEGIN IMMEDIATE", "TRACE:INSERT INTO bookings",
		"WRITE:main:bookings:18:", "TRIGGER w10_booking_constraint", "INSERT OR FAIL INTO w10_guard",
		"TRACE:ROLLBACK", "HOOK:ROLLBACK"});
}

p3::IncidentRecord MakeIncidentSeed(const std::string& incidentId, const std::string& eventId,
									const std::string& evidenceId) {
	const auto observed = At(10000);
	p3::Evidence evidence{evidenceId, observed, p3::EvidenceKind::Failure,
		p3::Error{p3::ErrorCode::StorageUnavailable, "synthetic W10 seed observation"}};
	p3::IncidentRecord record{};
	record.recordVersion = 1;
	record.incident.id = incidentId;
	record.incident.revision = 1;
	record.incident.status = p3::IncidentStatus::Detected;
	record.incident.kind = p3::IncidentKind::Unknown;
	record.incident.detectedAt = observed;
	record.incident.evidence.push_back(evidence);
	record.acceptedEventIds.push_back(eventId);
	return record;
}

p3::IncidentRecord MakeAppendCandidate(const p3::IncidentRecord& old, const std::string& eventId,
									   const std::string& evidenceId, std::int64_t atMs) {
	const auto observed = At(atMs);
	p3::Evidence evidence{evidenceId, observed, p3::EvidenceKind::Failure,
		p3::Error{p3::ErrorCode::StorageUnavailable, "synthetic W10 appended observation"}};
	p3::IncidentEvent event{eventId, old.incident.id, old.incident.revision, observed, evidence};
	const auto transitionResult = p3::IncidentStateMachine{}.apply(old, event);
	Require(std::holds_alternative<p3::Transition>(transitionResult), "state machine rejected a valid W10 append observation");
	const auto transition = std::get<p3::Transition>(transitionResult);
	Require(transition.reason == "AppendObservation", "state machine did not report AppendObservation");
	p3::IncidentRecord candidate = old;
	candidate.recordVersion = 2;
	candidate.incident.revision = transition.nextRevision;
	candidate.incident.status = transition.to;
	candidate.incident.evidence.push_back(std::move(evidence));
	candidate.acceptedEventIds.push_back(eventId);
	return candidate;
}

p3::SaveReceipt RequireSaveReceipt(const p3::Result<p3::SaveReceipt>& result, const char* context) {
	Require(std::holds_alternative<p3::SaveReceipt>(result), std::string(context) + " did not return SaveReceipt");
	return std::get<p3::SaveReceipt>(result);
}

p3::IncidentRecord RequireIncidentRecord(const p3::Result<p3::IncidentRecord>& result, const char* context) {
	Require(std::holds_alternative<p3::IncidentRecord>(result), std::string(context) + " load failed");
	return std::get<p3::IncidentRecord>(result);
}

std::vector<p3::IncidentRecord> RequireHistory(const p3::Result<std::vector<p3::IncidentRecord>>& result,
											   const char* context) {
	Require(std::holds_alternative<std::vector<p3::IncidentRecord>>(result), std::string(context) + " history failed");
	return std::get<std::vector<p3::IncidentRecord>>(result);
}

void CreateIncidentStore(const fs::path& path, const p3::IncidentRecord& seed, p3::SaveReceipt& receipt) {
	const std::string databasePath = path.u8string();
	{
		p3::SqliteIncidentRepository repository({databasePath, std::chrono::milliseconds(2000), p3::SqliteOpenMode::InitializeNew});
		receipt = RequireSaveReceipt(repository.save(seed, 0), "initial incident save");
		Require(receipt.incidentId == seed.incident.id && receipt.recordVersion == 1,
			"initial incident receipt identity/version mismatch");
	}
}

void InstallIncidentTrigger(sqlite3* db, const std::string& incidentId) {
	Exec(db, "CREATE TEMP TABLE w10_guard(k INTEGER PRIMARY KEY);");
	Exec(db, "INSERT INTO w10_guard(k) VALUES(1);");
	Exec(db, "CREATE TEMP TRIGGER w10_incident_constraint AFTER INSERT ON main.record_history WHEN NEW.incident_id=" +
		SqlLiteral(incidentId) + " AND NEW.record_version=2 BEGIN INSERT OR FAIL INTO w10_guard(k) VALUES(1); END;");
}

void RequireIncidentTrace(const Observation& observation) {
	Require(!observation.callbackFailed, "an observation callback could not record all events");
	RequireOrdered(observation, {"TRACE:BEGIN IMMEDIATE", "TRACE:INSERT INTO evidence", "WRITE:main:evidence:18:",
		"TRACE:UPDATE incidents", "WRITE:main:incidents:23:",
		"TRACE:INSERT INTO accepted_events", "WRITE:main:accepted_events:18:",
		"TRACE:INSERT INTO record_history", "WRITE:main:record_history:18:",
		"TRIGGER w10_incident_constraint", "INSERT OR FAIL INTO w10_guard", "TRACE:ROLLBACK", "HOOK:ROLLBACK"});
}

void RequireHistoryRecords(std::vector<p3::IncidentRecord> records,
	const std::vector<p3::IncidentRecord>& expected, const char* phase) {
	std::sort(records.begin(), records.end(), [](const auto& a, const auto& b) {
		return a.recordVersion < b.recordVersion;
	});
	Require(records.size() == expected.size(), std::string(phase) + ": incorrect history count");
	for (std::size_t i = 0; i < records.size(); ++i)
		Require(codec::Encode(records[i]) == codec::Encode(expected[i]), std::string(phase) + ": incorrect history record");
}

void VerifyReceipt(const fs::path& path, const p3::SaveReceipt& receipt, const p3::IncidentRecord& expected,
	const char* phase) {
	Require(receipt.incidentId == expected.incident.id && receipt.recordVersion == expected.recordVersion,
		std::string(phase) + ": receipt identity/version mismatch");
	Database db(path, SQLITE_OPEN_READONLY);
	const auto rows = QueryRows(db.Get(),
		"SELECT incident_id,record_version,committed_at_ms,canonical_record_json FROM main.record_history WHERE incident_id="
		+ SqlLiteral(receipt.incidentId) + " AND record_version=" + std::to_string(receipt.recordVersion));
	const std::vector<SqlRow> wanted{{{SQLITE_TEXT, receipt.incidentId},
		{SQLITE_INTEGER, std::to_string(receipt.recordVersion)},
		{SQLITE_INTEGER, std::to_string(receipt.committedAt.time_since_epoch().count())},
		{SQLITE_TEXT, codec::Encode(expected)}}};
	Require(rows == wanted, std::string(phase) + ": receipt/history SQL mismatch");
	db.Close();
	std::cout << phase << " incident=" << receipt.incidentId << " version=" << receipt.recordVersion
		<< " committed_at_ms=" << receipt.committedAt.time_since_epoch().count() << " receipt_match=1\n";
}

void VerifyIncident(const fs::path& path, const p3::IncidentRecord& expected,
	const std::vector<p3::IncidentRecord>& history, const char* phase) {
	p3::SqliteIncidentRepository reopened({path.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
	Require(codec::Encode(RequireIncidentRecord(reopened.load(expected.incident.id), phase)) == codec::Encode(expected),
		std::string(phase) + ": load mismatch");
	RequireHistoryRecords(RequireHistory(reopened.history(0, 10), phase), history, phase);
}

void RunIncidentCase(const std::string& runId) {
	TemporaryDirectory controlDirectory("incident_control");
	TemporaryDirectory failureDirectory("incident_failure");
	const fs::path controlPath = controlDirectory.DatabasePath("incident.sqlite");
	const fs::path failurePath = failureDirectory.DatabasePath("incident.sqlite");
	const std::string incidentId = "incident-" + runId;
	const std::string seedEventId = "seed-event-" + runId;
	const std::string seedEvidenceId = "seed-evidence-" + runId;
	const std::string failedEventId = "failed-event-" + runId;
	const std::string failedEvidenceId = "failed-evidence-" + runId;
	const std::string laterEventId = "later-event-" + runId;
	const std::string laterEvidenceId = "later-evidence-" + runId;
	const auto seed = MakeIncidentSeed(incidentId, seedEventId, seedEvidenceId);
	const auto candidate = MakeAppendCandidate(seed, failedEventId, failedEvidenceId, 11000);
	p3::SaveReceipt controlSeedReceipt{};
	p3::SaveReceipt failureSeedReceipt{};
	CreateIncidentStore(controlPath, seed, controlSeedReceipt);
	CreateIncidentStore(failurePath, seed, failureSeedReceipt);
	VerifyIncident(controlPath, seed, {seed}, "incident control seed");
	VerifyReceipt(controlPath, controlSeedReceipt, seed, "incident control seed");
	VerifyIncident(failurePath, seed, {seed}, "incident failure seed");
	VerifyReceipt(failurePath, failureSeedReceipt, seed, "incident failure seed");

	p3::SaveReceipt controlCandidateReceipt{};
	{
		p3::SqliteIncidentRepository control({controlPath.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		controlCandidateReceipt = RequireSaveReceipt(control.save(candidate, 1), "incident control save");
		Require(controlCandidateReceipt.incidentId == incidentId && controlCandidateReceipt.recordVersion == 2,
			"incident control receipt identity/version mismatch");
	}
	VerifyIncident(controlPath, candidate, {seed, candidate}, "incident control reopen");
	VerifyReceipt(controlPath, controlCandidateReceipt, candidate, "incident control reopen");
	(void)CaptureSnapshot(controlPath);
	std::cout << "INCIDENT control=1 reopened=1\n";

	const DatabaseSnapshot beforeFailure = CaptureSnapshot(failurePath);
	Observation observation;
	{
		AutoExtension extension(failurePath);
		p3::SqliteIncidentRepository repository({failurePath.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		extension.Cancel();
		sqlite3* writer = extension.Writer();
		InstallIncidentTrigger(writer, incidentId);
		std::cout << "INCIDENT trigger_target=" << incidentId << " version=2 event=" << failedEventId << " evidence=" << failedEvidenceId << '\n';
		Require(sqlite3_get_autocommit(writer) != 0, "incident writer was not in autocommit before save");
		p3::Result<p3::SaveReceipt> rejected = p3::Error{p3::ErrorCode::InternalError, "not executed"};
		{
			ObservationHooks hooks(writer, observation);
			rejected = repository.save(candidate, 1);
			const int autocommit = sqlite3_get_autocommit(writer);
			const int rollbacks = observation.rollbackCount;
			const int commits = observation.commitCount;
			hooks.Stop();
			PrintEvents(observation);
			std::cout << "INCIDENT observed rollback=" << rollbacks << " commit=" << commits
				<< " autocommit=" << autocommit << '\n';
			Require(rollbacks == 1, "incident failure did not invoke exactly one rollback hook");
			Require(commits == 0, "incident failure invoked the commit hook");
			Require(autocommit != 0, "incident save returned with an open transaction");
		}
		Require(std::holds_alternative<p3::Error>(rejected), "rejected incident save returned a SaveReceipt");
		const auto& error = std::get<p3::Error>(rejected);
		std::cout << "ACTUAL_ERROR code=" << static_cast<int>(error.code) << " message=" << error.sanitizedMessage << '\n';
		Require(error.code == p3::ErrorCode::Conflict && error.sanitizedMessage == "Incident integrity constraint",
			"incident constraint failure returned the wrong error contract");
		std::cout << "INCIDENT rejected code=Conflict message=" << error.sanitizedMessage << " receipt_or_result=0\n";
		RequireIncidentTrace(observation);
		VerifyIdentical(beforeFailure, SnapshotOn(writer), "incident writer_after_rollback");
	}

	const DatabaseSnapshot afterFailure = CaptureSnapshot(failurePath);
	VerifyIdentical(beforeFailure, afterFailure, "incident read_only_reopen");
	VerifyIncident(failurePath, seed, {seed}, "incident rollback reopen");
	VerifyReceipt(failurePath, failureSeedReceipt, seed, "incident rollback reopen");
	p3::IncidentRecord laterCandidate = MakeAppendCandidate(seed, laterEventId, laterEvidenceId, 12000);
	p3::SaveReceipt laterReceipt{};
	{
		p3::SqliteIncidentRepository reopened({failurePath.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		const auto loaded = RequireIncidentRecord(reopened.load(incidentId), "incident rollback reopen");
		Require(codec::Encode(loaded) == codec::Encode(seed), "incident load did not return the original seed after rollback");
		const auto history = RequireHistory(reopened.history(0, 10), "incident rollback reopen");
		Require(history.size() == 1 && codec::Encode(history.front()) == codec::Encode(seed),
			"incident history did not return exactly the original seed after rollback");
		Require(loaded.acceptedEventIds.size() == 1 && loaded.acceptedEventIds.front() == seedEventId,
			"failed incident event remained in the loaded record");
		Require(loaded.incident.evidence.size() == 1 && loaded.incident.evidence.front().id == seedEvidenceId,
			"failed incident evidence remained in the loaded record");
		laterReceipt = RequireSaveReceipt(reopened.save(laterCandidate, 1), "valid incident save after rollback");
		Require(laterReceipt.incidentId == incidentId && laterReceipt.recordVersion == 2,
			"valid incident save after rollback did not commit record version 2");
	}
	{
		p3::SqliteIncidentRepository reopened({failurePath.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		const auto loaded = RequireIncidentRecord(reopened.load(incidentId), "incident successful follow-up reopen");
		Require(codec::Encode(loaded) == codec::Encode(laterCandidate), "valid incident follow-up did not persist after reopen");
		const auto history = RequireHistory(reopened.history(0, 10), "incident successful follow-up reopen");
		RequireHistoryRecords(history, {seed, laterCandidate}, "incident follow-up");
		Require(std::find(loaded.acceptedEventIds.begin(), loaded.acceptedEventIds.end(), failedEventId) == loaded.acceptedEventIds.end(),
			"failed incident event ID appeared after the later successful save");
		Require(std::none_of(loaded.incident.evidence.begin(), loaded.incident.evidence.end(), [&](const p3::Evidence& evidence) {
			return evidence.id == failedEvidenceId;
		}), "failed incident evidence ID appeared after the later successful save");
	}
	VerifyReceipt(failurePath, failureSeedReceipt, seed, "incident follow-up seed");
	VerifyReceipt(failurePath, laterReceipt, laterCandidate, "incident follow-up");
	const auto afterFollowUp = CaptureSnapshot(failurePath);
	Require(std::any_of(afterFollowUp.tables.begin(), afterFollowUp.tables.end(), [&](const TableSnapshot& table) {
		if (table.name != "accepted_events") return false;
		return std::any_of(table.rows.begin(), table.rows.end(), [&](const SqlRow& row) {
			return std::any_of(row.begin(), row.end(), [&](const auto& cell) {
				return cell.first == SQLITE_TEXT && cell.second == laterEventId;
			});
		});
	}), "successful follow-up event was absent from the independent database snapshot");
	Require(std::none_of(afterFollowUp.tables.begin(), afterFollowUp.tables.end(), [&](const TableSnapshot& table) {
		return std::any_of(table.rows.begin(), table.rows.end(), [&](const SqlRow& row) {
			return std::any_of(row.begin(), row.end(), [&](const auto& cell) {
				return cell.first == SQLITE_TEXT && (cell.second == failedEventId || cell.second == failedEvidenceId);
			});
		});
	}), "failed event or evidence ID remained in a persisted table");

	controlDirectory.Remove();
	failureDirectory.Remove();
	std::cout << "INCIDENT evidence seed_version=1 rejected_version=2 later_version=2"
			  << " rollback=" << observation.rollbackCount << " commit=" << observation.commitCount
			  << " reopened=1 control=1 cleanup=1\n";
}

void RunBookingCase(const std::string& runId) {
	TemporaryDirectory controlDirectory("booking_control");
	TemporaryDirectory failureDirectory("booking_failure");
	const fs::path controlPath = controlDirectory.DatabasePath("booking.sqlite");
	const fs::path failurePath = failureDirectory.DatabasePath("booking.sqlite");
	const std::string oldId = "old-" + runId;
	const std::string candidateId = "candidate-" + runId;
	const std::string laterId = "later-" + runId;
	const auto candidate = BookingRequest(candidateId, 3000, 4000, "candidate");
	CreateBookingStore(controlPath, oldId);
	CreateBookingStore(failurePath, oldId);
	p3::BookingSnapshot initial{};
	{
		p3::SqliteBookingRepository reopened({failurePath.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		initial = RequireBookingSnapshot(reopened.snapshot(), "booking failure seed");
		Require(initial.revision == 1 && initial.bookings.size() == 1, "booking seed revision/count mismatch");
		Require(initial.bookings.front().id == oldId, "booking seed ID mismatch");
	}
	p3::BookingSnapshot controlInitial{};
	p3::BookingCreateResult controlResult{};
	{
		p3::SqliteBookingRepository control({controlPath.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		controlInitial = RequireBookingSnapshot(control.snapshot(), "booking control seed");
		controlResult = RequireBookingResult(control.createIfAvailable(candidate, At(2500)), "booking control");
		Require(controlResult.created && controlResult.booking.id == candidateId && controlResult.booking.version == 2,
			"booking control did not commit the expected candidate");
	}
	{
		p3::SqliteBookingRepository reopened({controlPath.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		const auto snapshot = RequireBookingSnapshot(reopened.snapshot(), "booking control reopen");
		controlInitial.revision = 2;
		controlInitial.bookings.push_back(controlResult.booking);
		Require(SameBookings(snapshot, controlInitial), "booking control records differ after reopen");
	}
	(void)CaptureSnapshot(controlPath);
	std::cout << "BOOKING control=1 reopened=1\n";

	const DatabaseSnapshot beforeFailure = CaptureSnapshot(failurePath);
	Observation observation;
	{
		AutoExtension extension(failurePath);
		p3::SqliteBookingRepository repository({failurePath.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		extension.Cancel();
		sqlite3* writer = extension.Writer();
		InstallBookingTrigger(writer, candidateId);
		std::cout << "BOOKING trigger_target=" << candidateId << '\n';
		Require(sqlite3_get_autocommit(writer) != 0, "booking writer was not in autocommit before save");
		p3::Result<p3::BookingCreateResult> rejected = p3::Error{p3::ErrorCode::InternalError, "not executed"};
		{
			ObservationHooks hooks(writer, observation);
			rejected = repository.createIfAvailable(candidate, At(2500));
			const int autocommit = sqlite3_get_autocommit(writer);
			const int rollbacks = observation.rollbackCount;
			const int commits = observation.commitCount;
			hooks.Stop();
			PrintEvents(observation);
			std::cout << "BOOKING observed rollback=" << rollbacks << " commit=" << commits
				<< " autocommit=" << autocommit << '\n';
			Require(rollbacks == 1, "booking failure did not invoke exactly one rollback hook");
			Require(commits == 0, "booking failure invoked the commit hook");
			Require(autocommit != 0, "booking create returned with an open transaction");
		}
		Require(std::holds_alternative<p3::Error>(rejected), "rejected booking returned BookingCreateResult");
		const auto& error = std::get<p3::Error>(rejected);
		std::cout << "ACTUAL_ERROR code=" << static_cast<int>(error.code) << " message=" << error.sanitizedMessage << '\n';
		Require(error.code == p3::ErrorCode::Conflict && error.sanitizedMessage == "booking constraint rejected",
			"booking constraint failure returned the wrong error contract");
		std::cout << "BOOKING rejected code=Conflict message=" << error.sanitizedMessage << " receipt_or_result=0\n";
		RequireBookingTrace(observation);
		VerifyIdentical(beforeFailure, SnapshotOn(writer), "booking writer_after_rollback");
	}

	const DatabaseSnapshot afterFailure = CaptureSnapshot(failurePath);
	VerifyIdentical(beforeFailure, afterFailure, "booking read_only_reopen");
	p3::BookingCreateResult laterResult{};
	{
		p3::SqliteBookingRepository reopened({failurePath.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		const auto snapshot = RequireBookingSnapshot(reopened.snapshot(), "booking rollback reopen");
		Require(SameBookings(initial, snapshot), "booking snapshot changed after rejected insert");
		Require(snapshot.bookings.front().id == oldId && snapshot.bookings.front().version == 1 &&
			snapshot.bookings.front().interval.start == At(1000) && snapshot.bookings.front().interval.end == At(2000) &&
			snapshot.bookings.front().syntheticLabel == "prior", "prior booking changed after rejected insert");
		Require(std::none_of(snapshot.bookings.begin(), snapshot.bookings.end(), [&](const p3::Booking& booking) {
			return booking.id == candidateId;
		}), "rejected booking ID remained after reopen");
		const auto rooms = reopened.listRooms();
		Require(std::holds_alternative<std::vector<p3::Room>>(rooms), "room listing failed after booking rollback");
		const auto& roomList = std::get<std::vector<p3::Room>>(rooms);
		Require(roomList.size() == 1 && roomList.front().id == "room-w10" && roomList.front().name == "Synthetic W10 room",
			"room state changed after booking rollback");
		laterResult = RequireBookingResult(reopened.createIfAvailable(
			BookingRequest(laterId, 5000, 6000, "after rollback"), At(4500)), "valid booking after rollback");
		Require(laterResult.created && laterResult.booking.version == 2 && laterResult.booking.id == laterId,
			"valid booking after rollback did not receive the next revision");
	}
	{
		p3::SqliteBookingRepository reopened({failurePath.u8string(), std::chrono::milliseconds(2000), p3::SqliteOpenMode::OpenExisting});
		const auto snapshot = RequireBookingSnapshot(reopened.snapshot(), "booking successful follow-up reopen");
		auto expected = initial;
		expected.revision = 2;
		expected.bookings.push_back(laterResult.booking);
		Require(SameBookings(expected, snapshot), "valid booking follow-up did not persist after reopen");
		Require(std::any_of(snapshot.bookings.begin(), snapshot.bookings.end(), [&](const p3::Booking& booking) {
			return booking.id == laterId && booking.version == 2;
		}), "valid follow-up booking was absent after reopen");
		Require(std::none_of(snapshot.bookings.begin(), snapshot.bookings.end(), [&](const p3::Booking& booking) {
			return booking.id == candidateId;
		}), "rejected booking ID appeared after later success");
	}
	const auto afterFollowUp = CaptureSnapshot(failurePath);
	Require(std::any_of(afterFollowUp.tables.begin(), afterFollowUp.tables.end(), [&](const TableSnapshot& table) {
		if (table.name != "bookings") return false;
		return std::any_of(table.rows.begin(), table.rows.end(), [&](const SqlRow& row) {
			return std::any_of(row.begin(), row.end(), [&](const auto& cell) { return cell.first == SQLITE_TEXT && cell.second == laterId; });
		});
	}), "successful follow-up booking was absent from independent database snapshot");
	Require(std::none_of(afterFollowUp.tables.begin(), afterFollowUp.tables.end(), [&](const TableSnapshot& table) {
		return std::any_of(table.rows.begin(), table.rows.end(), [&](const SqlRow& row) {
			return std::any_of(row.begin(), row.end(), [&](const auto& cell) { return cell.first == SQLITE_TEXT && cell.second == candidateId; });
		});
	}), "rejected booking ID remained in a persisted table");

	controlDirectory.Remove();
	failureDirectory.Remove();
	std::cout << "BOOKING evidence old_revision=1 rejected_candidate_revision=2 later_revision=2"
			  << " rollback=" << observation.rollbackCount << " commit=" << observation.commitCount
			  << " reopened=1 control=1 cleanup=1\n";
}

int Run(const std::string& selectedCase) {
	const std::string runId = NewRunId();
	CalibrateConstraint();
	if (selectedCase == "booking_constraint") {
		RunBookingCase(runId);
	} else if (selectedCase == "incident_constraint") {
		RunIncidentCase(runId);
	} else {
		throw std::runtime_error("unknown case: " + selectedCase);
	}
	std::cout << "RS24_W10_PASS case=" << selectedCase << " run=" << runId
			  << " rollback=1 reopened=1\n";
	return 0;
}

} // namespace

int main(int argc, char** argv) {
	if (argc != 3 || std::string(argv[1]) != "--case" ||
		(std::string(argv[2]) != "booking_constraint" && std::string(argv[2]) != "incident_constraint")) {
		std::cerr << "usage: rs24_w10_transaction_rollback_tests --case booking_constraint|incident_constraint\n";
		return 2;
	}
	try {
		return Run(argv[2]);
	} catch (const std::exception& error) {
		std::cerr << "RS24_W10_FAIL " << error.what() << '\n';
		return 1;
	}
}
