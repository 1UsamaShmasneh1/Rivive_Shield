#include "IncidentSqliteOpenValidation.h"

#include <cerrno>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace rivive::rs24::incident_sqlite_testing {
namespace {

[[noreturn]] void ThrowSqlite(sqlite3* database, const std::string& operation, int result) {
	const char* detail = database ? sqlite3_errmsg(database) : sqlite3_errstr(result);
	throw std::runtime_error(operation + ": " + (detail ? detail : "unknown SQLite error"));
}

void CheckSqlite(sqlite3* database, int result, const std::string& operation) {
	if (result != SQLITE_OK) ThrowSqlite(database, operation, result);
}

class Statement final {
public:
	Statement(sqlite3* database, const char* sql, int length = -1) : database_(database) {
		const int result = sqlite3_prepare_v2(database_, sql, length, &statement_, nullptr);
		if (result != SQLITE_OK) {
			if (statement_) sqlite3_finalize(statement_);
			statement_ = nullptr;
			ThrowSqlite(database_, "prepare statement", result);
		}
	}

	~Statement() {
		if (statement_) sqlite3_finalize(statement_);
	}

	Statement(sqlite3* database, sqlite3_stmt* statement) noexcept : database_(database), statement_(statement) {}
	Statement(const Statement&) = delete;
	Statement& operator=(const Statement&) = delete;

	sqlite3_stmt* get() const noexcept { return statement_; }

private:
	sqlite3* database_;
	sqlite3_stmt* statement_ = nullptr;
};

void Execute(sqlite3* database, const char* sql) {
	char* error = nullptr;
	const int result = sqlite3_exec(database, sql, nullptr, nullptr, &error);
	if (result == SQLITE_OK) return;
	const std::string detail = error ? error : sqlite3_errmsg(database);
	sqlite3_free(error);
	throw std::runtime_error(std::string("execute SQL: ") + detail);
}

std::string ReadSingleText(sqlite3* database, const char* sql, const char* description) {
	Statement statement(database, sql);
	const int result = sqlite3_step(statement.get());
	if (result == SQLITE_DONE) throw std::runtime_error(std::string(description) + " is missing");
	if (result != SQLITE_ROW) ThrowSqlite(database, description, result);
	if (sqlite3_column_type(statement.get(), 0) != SQLITE_TEXT) {
		throw std::runtime_error(std::string(description) + " is not text");
	}
	const auto* text = sqlite3_column_text(statement.get(), 0);
	const std::string value(reinterpret_cast<const char*>(text), static_cast<std::size_t>(sqlite3_column_bytes(statement.get(), 0)));
	const int finalResult = sqlite3_step(statement.get());
	if (finalResult == SQLITE_ROW) throw std::runtime_error(std::string(description) + " is not a single value");
	if (finalResult != SQLITE_DONE) ThrowSqlite(database, description, finalResult);
	return value;
}

int ReadSingleInteger(sqlite3* database, const char* sql, const char* description);

void ConfigureConnection(sqlite3* database, bool configureWal = false) {
	Execute(database, "PRAGMA foreign_keys=ON");
	if (ReadSingleInteger(database, "PRAGMA foreign_keys", "PRAGMA foreign_keys") != 1) {
		throw std::runtime_error("foreign_keys could not be enabled on this connection");
	}
	Execute(database, "PRAGMA synchronous=FULL");
	if (ReadSingleInteger(database, "PRAGMA synchronous", "PRAGMA synchronous") != 2) {
		throw std::runtime_error("synchronous=FULL could not be set on this connection");
	}
	if (configureWal) {
		Execute(database, "PRAGMA journal_mode=WAL");
		if (ReadSingleText(database, "PRAGMA journal_mode", "PRAGMA journal_mode") != "wal") {
			throw std::runtime_error("journal_mode=WAL could not be set before initialization transaction");
		}
	}
}

int ReadSingleInteger(sqlite3* database, const char* sql, const char* description) {
	Statement statement(database, sql);
	const int result = sqlite3_step(statement.get());
	if (result == SQLITE_DONE) throw std::runtime_error(std::string(description) + " is missing");
	if (result != SQLITE_ROW) ThrowSqlite(database, description, result);
	if (sqlite3_column_type(statement.get(), 0) != SQLITE_INTEGER) {
		throw std::runtime_error(std::string(description) + " is not an integer");
	}
	const sqlite3_int64 value = sqlite3_column_int64(statement.get(), 0);
	const int finalResult = sqlite3_step(statement.get());
	if (finalResult == SQLITE_ROW) throw std::runtime_error(std::string(description) + " is not a single value");
	if (finalResult != SQLITE_DONE) ThrowSqlite(database, description, finalResult);
	if (value < 0 || value > 2147483647) {
		throw std::runtime_error(std::string(description) + " is outside the supported range");
	}
	return static_cast<int>(value);
}

std::vector<SchemaObject> ReadSchema(sqlite3* database) {
	Statement statement(database,
		"SELECT type, name, tbl_name, sql FROM main.sqlite_schema "
		"WHERE name NOT LIKE 'sqlite_%' ORDER BY type, name, tbl_name, sql");
	std::vector<SchemaObject> objects;
	for (;;) {
		const int result = sqlite3_step(statement.get());
		if (result == SQLITE_DONE) break;
		if (result != SQLITE_ROW) ThrowSqlite(database, "read schema", result);
		SchemaObject object;
		for (int column = 0; column != 4; ++column) {
			const auto* text = sqlite3_column_text(statement.get(), column);
			const int bytes = sqlite3_column_bytes(statement.get(), column);
			const std::string value = text ? std::string(reinterpret_cast<const char*>(text), static_cast<std::size_t>(bytes)) : std::string();
			switch (column) {
			case 0: object.type = value; break;
			case 1: object.name = value; break;
			case 2: object.tableName = value; break;
			case 3: object.sql = value; break;
			}
		}
		objects.push_back(std::move(object));
	}
	return objects;
}

std::string NormalizeControlStatement(const char* sql) {
	std::string normalized = sql ? sql : "";
	const auto first = normalized.find_first_not_of(" \t\r\n");
	if (first == std::string::npos) return {};
	normalized.erase(0, first);
	while (!normalized.empty() && (normalized.back() == ';' || normalized.back() == ' ' || normalized.back() == '\t' || normalized.back() == '\r' || normalized.back() == '\n')) {
		normalized.pop_back();
	}
	for (char& character : normalized) {
		if (character >= 'a' && character <= 'z') character = static_cast<char>(character - 'a' + 'A');
	}
	return normalized;
}

void ExecuteScript(sqlite3* database, std::string_view script, InitializationFailurePoint failurePoint, bool requireWal) {
	if (script.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
		throw std::runtime_error("schema script exceeds SQLite parser input length");
	}
	const char* cursor = script.data();
	const char* const end = cursor + script.size();
	bool transactionSeen = false;
	bool commitMarkerSeen = false;
	bool injectedFailure = false;

	while (cursor < end) {
		sqlite3_stmt* rawStatement = nullptr;
		const char* tail = nullptr;
		const auto remaining = static_cast<int>(end - cursor);
		const int result = sqlite3_prepare_v2(database, cursor, remaining, &rawStatement, &tail);
		if (result != SQLITE_OK) {
			if (rawStatement) sqlite3_finalize(rawStatement);
			ThrowSqlite(database, "prepare schema script", result);
		}
		if (!tail || tail <= cursor) {
			if (rawStatement) sqlite3_finalize(rawStatement);
			throw std::runtime_error("schema script parser made no progress");
		}
		cursor = tail;
		if (!rawStatement) continue;
		Statement statement(database, rawStatement);
		const std::string control = NormalizeControlStatement(sqlite3_sql(statement.get()));
		if (commitMarkerSeen) throw std::runtime_error("schema script contains a statement after COMMIT");
		if (control == "BEGIN IMMEDIATE") {
			if (transactionSeen || sqlite3_get_autocommit(database) == 0) throw std::runtime_error("schema script contains an unexpected nested BEGIN");
			if (requireWal && ReadSingleText(database, "PRAGMA journal_mode", "PRAGMA journal_mode") != "wal") {
				throw std::runtime_error("WAL mode was not configured before the initialization transaction");
			}
			Execute(database, "BEGIN IMMEDIATE");
			transactionSeen = true;
			continue;
		}
		if (control == "COMMIT") {
			if (!transactionSeen || sqlite3_get_autocommit(database) != 0) throw std::runtime_error("schema script COMMIT marker is outside its transaction");
			commitMarkerSeen = true;
			continue;
		}
		if (control.rfind("BEGIN", 0) == 0 || control == "END" || control.rfind("SAVEPOINT", 0) == 0 || control.rfind("RELEASE", 0) == 0 || control.rfind("ROLLBACK", 0) == 0) {
			throw std::runtime_error("schema script contains unsupported transaction control");
		}
		if (transactionSeen && sqlite3_get_autocommit(database) != 0) throw std::runtime_error("schema script ended its transaction before validation");
		int stepResult = SQLITE_OK;
		while ((stepResult = sqlite3_step(statement.get())) == SQLITE_ROW) {}
		if (stepResult != SQLITE_DONE) ThrowSqlite(database, "execute schema script", stepResult);
		if (failurePoint == InitializationFailurePoint::AfterFirstPersistentSchemaChange && transactionSeen && !injectedFailure && !ReadSchema(database).empty()) {
			injectedFailure = true;
			Execute(database, "INSERT INTO __rs24_forced_failure_missing_table VALUES (1)");
		}
	}

	if (!transactionSeen || !commitMarkerSeen) throw std::runtime_error("schema script must contain one BEGIN IMMEDIATE and one COMMIT marker");
	if (sqlite3_get_autocommit(database) != 0) throw std::runtime_error("schema script left its transaction before final validation");
	if (failurePoint == InitializationFailurePoint::AfterFirstPersistentSchemaChange && !injectedFailure) {
		throw std::runtime_error("forced DDL-failure point was not reached");
	}
}

class RollbackOnExit final {
public:
	explicit RollbackOnExit(sqlite3* database) noexcept : database_(database) {}
	~RollbackOnExit() {
		if (database_ && sqlite3_get_autocommit(database_) == 0) sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
	}
	void Rollback() {
		if (sqlite3_get_autocommit(database_) != 0) return;
		const int result = sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
		CheckSqlite(database_, result, "rollback failed test initialization");
	}
	RollbackOnExit(const RollbackOnExit&) = delete;
	RollbackOnExit& operator=(const RollbackOnExit&) = delete;
private:
	sqlite3* database_;
};

void ValidateIntegrity(sqlite3* database) {
	Statement quickCheck(database, "PRAGMA quick_check");
	const int result = sqlite3_step(quickCheck.get());
	if (result != SQLITE_ROW) ThrowSqlite(database, "run quick_check", result);
	const auto* text = sqlite3_column_text(quickCheck.get(), 0);
	if (!text || std::string(reinterpret_cast<const char*>(text)) != "ok" || sqlite3_step(quickCheck.get()) != SQLITE_DONE) {
		throw std::runtime_error("database quick_check did not return exactly 'ok'");
	}

	Statement foreignKeyCheck(database, "PRAGMA foreign_key_check");
	const int foreignKeyResult = sqlite3_step(foreignKeyCheck.get());
	if (foreignKeyResult != SQLITE_DONE) {
		if (foreignKeyResult == SQLITE_ROW) throw std::runtime_error("database contains foreign-key violations");
		ThrowSqlite(database, "run foreign_key_check", foreignKeyResult);
	}
}

void ValidateSchemaAndVersion(sqlite3* database, const TestOnlySchemaIdentity& identity, bool requireWalMode, bool forceFailure = false) {
	const int userVersion = ReadSingleInteger(database, "PRAGMA user_version", "PRAGMA user_version");
	if (userVersion != identity.userVersion()) throw std::runtime_error("unsupported SQLite user_version");

	const auto actualSchema = ReadSchema(database);
	if (actualSchema != identity.schemaObjects()) {
		throw std::runtime_error("SQLite schema does not exactly match the supplied test-only schema identity");
	}

	Statement marker(database, "SELECT singleton, version FROM incident_schema_version ORDER BY singleton");
	const int first = sqlite3_step(marker.get());
	if (first != SQLITE_ROW || sqlite3_column_type(marker.get(), 0) != SQLITE_INTEGER ||
		sqlite3_column_type(marker.get(), 1) != SQLITE_INTEGER ||
		sqlite3_column_int64(marker.get(), 0) != 1 ||
		sqlite3_column_int64(marker.get(), 1) != identity.userVersion()) {
		throw std::runtime_error("incident schema version marker is missing or inconsistent");
	}
	if (sqlite3_step(marker.get()) != SQLITE_DONE) throw std::runtime_error("incident schema version marker is not unique");
	if (requireWalMode && ReadSingleText(database, "PRAGMA journal_mode", "PRAGMA journal_mode") != "wal") {
		throw std::runtime_error("database journal mode is not WAL");
	}
	ValidateIntegrity(database);
	if (forceFailure) throw std::runtime_error("injected final schema validation failure before commit");
}

sqlite3* OpenDatabase(const std::filesystem::path& path, int flags) {
	const std::string utf8Path = path.u8string();
	sqlite3* database = nullptr;
	const int result = sqlite3_open_v2(utf8Path.c_str(), &database, flags, nullptr);
	if (result != SQLITE_OK) {
		const std::string detail = database ? sqlite3_errmsg(database) : sqlite3_errstr(result);
		if (database) sqlite3_close_v2(database);
		throw std::runtime_error("open SQLite database: " + detail);
	}
	return database;
}

void CreateExclusiveEmptyFile(const std::filesystem::path& path) {
#if defined(_WIN32)
	HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "create test database exclusively");
	}
	if (!CloseHandle(file)) {
		const DWORD error = GetLastError();
		DeleteFileW(path.c_str());
		throw std::system_error(static_cast<int>(error), std::system_category(), "close newly-created test database");
	}
#else
	const int descriptor = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
	if (descriptor < 0) throw std::system_error(errno, std::generic_category(), "create test database exclusively");
	if (::close(descriptor) != 0) throw std::system_error(errno, std::generic_category(), "close newly-created test database");
#endif
}

}

bool SchemaObject::operator==(const SchemaObject& other) const noexcept {
	return type == other.type && name == other.name && tableName == other.tableName && sql == other.sql;
}

TestOnlySchemaIdentity::TestOnlySchemaIdentity(int userVersion, std::string schemaSql, std::vector<SchemaObject> objects)
	: userVersion_(userVersion), schemaSql_(std::move(schemaSql)), objects_(std::move(objects)) {}

int TestOnlySchemaIdentity::userVersion() const noexcept { return userVersion_; }
const std::string& TestOnlySchemaIdentity::schemaSql() const noexcept { return schemaSql_; }
const std::vector<SchemaObject>& TestOnlySchemaIdentity::schemaObjects() const noexcept { return objects_; }

Connection::Connection(sqlite3* database) noexcept : database_(database) {}

Connection::~Connection() {
	if (!database_) return;
	if (sqlite3_get_autocommit(database_) == 0) sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
	sqlite3_close_v2(database_);
}

Connection::Connection(Connection&& other) noexcept : database_(std::exchange(other.database_, nullptr)) {}

Connection& Connection::operator=(Connection&& other) noexcept {
	if (this == &other) return *this;
	if (database_) {
		if (sqlite3_get_autocommit(database_) == 0) sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
		sqlite3_close_v2(database_);
	}
	database_ = std::exchange(other.database_, nullptr);
	return *this;
}

sqlite3* Connection::nativeHandle() const noexcept { return database_; }
Connection::operator bool() const noexcept { return database_ != nullptr; }

TestOnlySchemaIdentity CreateTestOnlySchemaIdentity(std::string_view schemaSql, int expectedUserVersion) {
	if (expectedUserVersion <= 0) throw std::invalid_argument("test-only user_version must be positive");
	sqlite3* raw = OpenDatabase(":memory:", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX);
	Connection database(raw);
	ConfigureConnection(database.nativeHandle());
	RollbackOnExit rollback(database.nativeHandle());
	ExecuteScript(database.nativeHandle(), schemaSql, InitializationFailurePoint::None, false);
	const TestOnlySchemaIdentity identity(
		expectedUserVersion,
		std::string(schemaSql),
		ReadSchema(database.nativeHandle()));
	if (identity.schemaObjects().empty()) throw std::runtime_error("test schema SQL created no persistent schema objects");
	ValidateSchemaAndVersion(database.nativeHandle(), identity, false);
	Execute(database.nativeHandle(), "COMMIT");
	if (sqlite3_get_autocommit(database.nativeHandle()) == 0) throw std::runtime_error("test-only identity transaction did not commit");
	return identity;
}

void InitializeNewForTesting(
	const std::filesystem::path& path,
	const TestOnlySchemaIdentity& identity,
	std::string_view schemaSql,
	InitializationFailurePoint failurePoint,
	std::function<void()> beforeCommitTestHook,
	bool flushUncommittedPagesForTesting) {
	if (schemaSql != identity.schemaSql()) {
		throw std::invalid_argument("test schema SQL differs from the supplied test-only identity");
	}
	CreateExclusiveEmptyFile(path);
	Connection database(OpenDatabase(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX));
	ConfigureConnection(database.nativeHandle(), true);
	RollbackOnExit rollback(database.nativeHandle());
	try {
		ExecuteScript(database.nativeHandle(), schemaSql, failurePoint, true);
		ValidateSchemaAndVersion(database.nativeHandle(), identity, true,
			failurePoint == InitializationFailurePoint::DuringFinalValidation);
		if (flushUncommittedPagesForTesting) {
			CheckSqlite(database.nativeHandle(), sqlite3_db_cacheflush(database.nativeHandle()),
				"flush uncommitted test pages to WAL");
		}
		if (beforeCommitTestHook) beforeCommitTestHook();
		Execute(database.nativeHandle(), "COMMIT");
		if (sqlite3_get_autocommit(database.nativeHandle()) == 0) throw std::runtime_error("validated initialization did not commit");
	} catch (const std::exception& initializationError) {
		const std::string detail = initializationError.what();
		try {
			rollback.Rollback();
		} catch (const std::exception& rollbackError) {
			throw std::runtime_error("test initialization failed (" + detail + ") and rollback failed (" + rollbackError.what() + ")");
		}
		throw;
	}
}

Connection OpenExisting(const std::filesystem::path& path, const TestOnlySchemaIdentity& identity) {
	std::error_code statusError;
	if (!std::filesystem::is_regular_file(path, statusError) || statusError) {
		throw std::runtime_error("database path does not identify an existing regular file");
	}
	Connection database(OpenDatabase(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX));
	ConfigureConnection(database.nativeHandle());
	ValidateSchemaAndVersion(database.nativeHandle(), identity, true);
	return database;
}

}
