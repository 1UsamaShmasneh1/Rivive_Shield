#include "IncidentSqliteOpenValidation.h"
#include "IncidentSqliteTestSchema.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace incident_sqlite = ::rivive::rs24::incident_sqlite_testing;
namespace {

void Require(bool condition, const char* message) {
	if (!condition) throw std::runtime_error(message);
}

template<class Action>
void RequireThrows(Action action, const char* message) {
	bool threw = false;
	try {
		action();
	} catch (const std::exception&) {
		threw = true;
	}
	Require(threw, message);
}

class TemporaryDirectory final {
public:
	TemporaryDirectory() {
		const auto base = std::filesystem::temp_directory_path();
		std::random_device random;
		for (int attempt = 0; attempt != 64; ++attempt) {
			const auto suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
				"-" + std::to_string(random());
			path_ = base / ("rs24-incident-open-validation-" + suffix);
			std::error_code error;
			if (std::filesystem::create_directory(path_, error)) return;
			if (error && error != std::errc::file_exists) throw std::filesystem::filesystem_error("create test directory", path_, error);
		}
		throw std::runtime_error("could not create a unique test directory");
	}

	~TemporaryDirectory() {
		std::error_code error;
		std::filesystem::remove_all(path_, error);
	}

	const std::filesystem::path& path() const noexcept { return path_; }

private:
	std::filesystem::path path_;
};

class TestStatement final {
public:
	TestStatement(sqlite3* database, const char* sql) {
		const int result = sqlite3_prepare_v2(database, sql, -1, &statement_, nullptr);
		if (result != SQLITE_OK) {
			const std::string detail = sqlite3_errmsg(database);
			if (statement_) sqlite3_finalize(statement_);
			statement_ = nullptr;
			throw std::runtime_error("prepare test query: " + detail);
		}
	}
	~TestStatement() { if (statement_) sqlite3_finalize(statement_); }
	TestStatement(const TestStatement&) = delete;
	TestStatement& operator=(const TestStatement&) = delete;
	sqlite3_stmt* get() const noexcept { return statement_; }
private:
	sqlite3_stmt* statement_ = nullptr;
};

class RawDatabase final {
public:
	RawDatabase(const std::filesystem::path& path, int flags) {
		const std::string utf8Path = path.u8string();
		const int result = sqlite3_open_v2(utf8Path.c_str(), &database_, flags, nullptr);
		if (result != SQLITE_OK) {
			const std::string detail = database_ ? sqlite3_errmsg(database_) : sqlite3_errstr(result);
			if (database_) sqlite3_close_v2(database_);
			database_ = nullptr;
			throw std::runtime_error("open test database: " + detail);
		}
	}

	~RawDatabase() {
		if (database_) {
			if (sqlite3_get_autocommit(database_) == 0) sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
			sqlite3_close_v2(database_);
		}
	}

	RawDatabase(const RawDatabase&) = delete;
	RawDatabase& operator=(const RawDatabase&) = delete;
	sqlite3* get() const noexcept { return database_; }

private:
	sqlite3* database_ = nullptr;
};

void Execute(sqlite3* database, const char* sql) {
	char* error = nullptr;
	const int result = sqlite3_exec(database, sql, nullptr, nullptr, &error);
	if (result == SQLITE_OK) return;
	const std::string detail = error ? error : sqlite3_errmsg(database);
	sqlite3_free(error);
	throw std::runtime_error("execute test SQL: " + detail);
}

std::vector<std::string> ReadDatabaseSnapshot(const std::filesystem::path& path) {
	RawDatabase database(path, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX);
	std::vector<std::string> snapshot;
	const auto appendQuery = [&](const char* sql, int columns) {
		TestStatement statement(database.get(), sql);
		for (;;) {
			const int result = sqlite3_step(statement.get());
			if (result == SQLITE_DONE) break;
			if (result != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(database.get()));
			std::string row;
			for (int column = 0; column != columns; ++column) {
				if (column != 0) row.push_back('\x1f');
				if (sqlite3_column_type(statement.get(), column) == SQLITE_NULL) {
					row += "<NULL>";
				} else if (sqlite3_column_type(statement.get(), column) == SQLITE_BLOB) {
					const auto* bytes = static_cast<const char*>(sqlite3_column_blob(statement.get(), column));
					row.append(bytes, static_cast<std::size_t>(sqlite3_column_bytes(statement.get(), column)));
				} else {
					const auto* bytes = sqlite3_column_text(statement.get(), column);
					row.append(reinterpret_cast<const char*>(bytes), static_cast<std::size_t>(sqlite3_column_bytes(statement.get(), column)));
				}
			}
			snapshot.push_back(std::move(row));
		}
	};
	appendQuery("SELECT type, name, tbl_name, sql FROM sqlite_schema ORDER BY type, name", 4);
	appendQuery("PRAGMA user_version", 1);
	appendQuery("SELECT value FROM sentinel ORDER BY rowid", 1);
	return snapshot;
}

std::vector<char> ReadBytes(const std::filesystem::path& path) {
	std::ifstream input(path, std::ios::binary);
	if (!input) throw std::runtime_error("could not read test file bytes");
	return std::vector<char>(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void WriteBytes(const std::filesystem::path& path, const std::vector<char>& bytes) {
	std::ofstream output(path, std::ios::binary | std::ios::trunc);
	if (!output) throw std::runtime_error("could not rewrite owned test fixture");
	output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
	if (!output) throw std::runtime_error("could not write owned test fixture");
}

int ReadPragmaInt(sqlite3* database, const char* pragma) {
	TestStatement statement(database, pragma);
	if (sqlite3_step(statement.get()) != SQLITE_ROW || sqlite3_column_type(statement.get(), 0) != SQLITE_INTEGER) {
		throw std::runtime_error(std::string("invalid pragma result: ") + pragma);
	}
	const int value = sqlite3_column_int(statement.get(), 0);
	if (sqlite3_step(statement.get()) != SQLITE_DONE) throw std::runtime_error(std::string("multiple pragma results: ") + pragma);
	return value;
}

std::string ReadPragmaText(sqlite3* database, const char* pragma) {
	TestStatement statement(database, pragma);
	if (sqlite3_step(statement.get()) != SQLITE_ROW || sqlite3_column_type(statement.get(), 0) != SQLITE_TEXT) {
		throw std::runtime_error(std::string("invalid pragma result: ") + pragma);
	}
	const auto* text = sqlite3_column_text(statement.get(), 0);
	const std::string value(reinterpret_cast<const char*>(text), static_cast<std::size_t>(sqlite3_column_bytes(statement.get(), 0)));
	if (sqlite3_step(statement.get()) != SQLITE_DONE) throw std::runtime_error(std::string("multiple pragma results: ") + pragma);
	return value;
}

void RequireNoProjectSchemaAndVersionZero(const std::filesystem::path& path) {
	RawDatabase reopened(path, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX);
	TestStatement schemaCount(reopened.get(), "SELECT COUNT(*) FROM sqlite_schema WHERE name NOT LIKE 'sqlite_%'");
	Require(sqlite3_step(schemaCount.get()) == SQLITE_ROW && sqlite3_column_int(schemaCount.get(), 0) == 0,
		"rollback left project schema objects behind");
	TestStatement version(reopened.get(), "PRAGMA user_version");
	Require(sqlite3_step(version.get()) == SQLITE_ROW && sqlite3_column_int(version.get(), 0) == 0,
		"rollback left a new user_version");
}

incident_sqlite::TestOnlySchemaIdentity TestSchemaIdentity() {
	return incident_sqlite::CreateTestOnlySchemaIdentity(incident_sqlite::kReviewSchemaSqlForTesting, 1);
}

void TestInitializeOpenReopen() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "new-incident.sqlite";
	const auto identity = TestSchemaIdentity();
	incident_sqlite::InitializeNewForTesting(path, identity, incident_sqlite::kReviewSchemaSqlForTesting);
	Require(std::filesystem::is_regular_file(path), "test initializer did not create its new database");
	{
		auto opened = incident_sqlite::OpenExisting(path, identity);
		Require(static_cast<bool>(opened), "OpenExisting returned an empty connection");
		Require(sqlite3_db_readonly(opened.nativeHandle(), "main") == 0, "validated connection is not writable");
		Require(ReadPragmaInt(opened.nativeHandle(), "PRAGMA foreign_keys") == 1, "foreign_keys was not enabled on open");
		Require(ReadPragmaInt(opened.nativeHandle(), "PRAGMA synchronous") == 2, "synchronous FULL was not selected on open");
	}
	{
		auto reopened = incident_sqlite::OpenExisting(path, identity);
		Require(sqlite3_db_readonly(reopened.nativeHandle(), "main") == 0, "reopened connection is not writable");
	}
}

void TestMissingPathDoesNotCreate() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "must-remain-missing.sqlite";
	const auto identity = TestSchemaIdentity();
	Require(!std::filesystem::exists(path), "missing-path fixture already exists");
	RequireThrows([&] { (void)incident_sqlite::OpenExisting(path, identity); }, "missing path was accepted");
	Require(!std::filesystem::exists(path), "OpenExisting created a missing database file");
}

void TestNonSqliteFileUnchanged() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "not-sqlite.db";
	const std::string original = "RS24-NOT-SQLITE-FILE-PRESERVED";
	{
		std::ofstream output(path, std::ios::binary | std::ios::out);
		output.write(original.data(), static_cast<std::streamsize>(original.size()));
		if (!output) throw std::runtime_error("could not create non-SQLite fixture");
	}
	const auto before = ReadBytes(path);
	const auto identity = TestSchemaIdentity();
	RequireThrows([&] { (void)incident_sqlite::OpenExisting(path, identity); }, "non-SQLite file was accepted");
	Require(ReadBytes(path) == before, "OpenExisting altered the non-SQLite file");
}

void TestUnsupportedVersionUnchanged() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "unsupported-version.sqlite";
	{
		RawDatabase database(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX);
		Execute(database.get(), "CREATE TABLE sentinel(value TEXT NOT NULL); INSERT INTO sentinel VALUES('preserve-this-row'); PRAGMA user_version=9;");
	}
	const auto beforeSchemaAndRows = ReadDatabaseSnapshot(path);
	const auto beforeBytes = ReadBytes(path);
	const auto identity = TestSchemaIdentity();
	RequireThrows(
		[&] { incident_sqlite::InitializeNewForTesting(path, identity, incident_sqlite::kReviewSchemaSqlForTesting); },
		"test initializer accepted an existing database");
	RequireThrows([&] { (void)incident_sqlite::OpenExisting(path, identity); }, "unsupported user_version was accepted");
	Require(ReadDatabaseSnapshot(path) == beforeSchemaAndRows, "unsupported database schema, rows or version changed");
	Require(ReadBytes(path) == beforeBytes, "unsupported database bytes changed during rejected open");
}

void TestUnexpectedSchemaUnchanged() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "unexpected-schema.sqlite";
	{
		RawDatabase database(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX);
		Execute(database.get(), "CREATE TABLE sentinel(value TEXT NOT NULL); INSERT INTO sentinel VALUES('preserve-this-row'); PRAGMA user_version=1;");
	}
	const auto beforeSchemaAndRows = ReadDatabaseSnapshot(path);
	const auto beforeBytes = ReadBytes(path);
	const auto identity = TestSchemaIdentity();
	RequireThrows([&] { (void)incident_sqlite::OpenExisting(path, identity); }, "unexpected schema was accepted");
	Require(ReadDatabaseSnapshot(path) == beforeSchemaAndRows, "unexpected database schema, rows or version changed");
	Require(ReadBytes(path) == beforeBytes, "unexpected database bytes changed during rejected open");
}

void TestCorruptSqliteFileUnchanged() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "corrupt.sqlite";
	{
		RawDatabase database(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX);
		Execute(database.get(), "CREATE TABLE sentinel(value INTEGER); INSERT INTO sentinel VALUES(23);");
	}
	auto corruptedBytes = ReadBytes(path);
	Require(corruptedBytes.size() > 100, "SQLite fixture is too short to corrupt safely");
	corruptedBytes[16] = 0;
	corruptedBytes[17] = 0;
	WriteBytes(path, corruptedBytes);
	const auto beforeBytes = ReadBytes(path);
	const auto identity = TestSchemaIdentity();
	RequireThrows([&] { (void)incident_sqlite::OpenExisting(path, identity); }, "corrupt SQLite file was accepted");
	Require(ReadBytes(path) == beforeBytes, "OpenExisting altered the corrupt SQLite file");
}

void TestForcedFailureRollsBackSchema() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "forced-failure.sqlite";
	const auto identity = TestSchemaIdentity();
	RequireThrows(
		[&] { incident_sqlite::InitializeNewForTesting(path, identity, incident_sqlite::kReviewSchemaSqlForTesting,
			incident_sqlite::InitializationFailurePoint::AfterFirstPersistentSchemaChange); },
		"injected initialization failure was not surfaced");
	Require(std::filesystem::is_regular_file(path), "failed fresh initialization lost ownership of its test file");
	RequireNoProjectSchemaAndVersionZero(path);
	RequireThrows([&] { (void)incident_sqlite::OpenExisting(path, identity); }, "partially initialized database was accepted");
}

void TestValidationFailureRollsBackBeforeCommit() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "validation-failure.sqlite";
	const auto identity = TestSchemaIdentity();
	RequireThrows(
		[&] { incident_sqlite::InitializeNewForTesting(path, identity, incident_sqlite::kReviewSchemaSqlForTesting,
			incident_sqlite::InitializationFailurePoint::DuringFinalValidation); },
		"injected final validation failure was not surfaced");
	Require(std::filesystem::is_regular_file(path), "failed fresh initialization lost ownership of its test file");
	RequireNoProjectSchemaAndVersionZero(path);
	RequireThrows([&] { (void)incident_sqlite::OpenExisting(path, identity); }, "rolled-back validation failure database was accepted");
}

void TestJournalModeSurvivesTransactionRollback() {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "journal-mode-rollback.sqlite";
	const auto identity = TestSchemaIdentity();
	RequireThrows(
		[&] { incident_sqlite::InitializeNewForTesting(path, identity, incident_sqlite::kReviewSchemaSqlForTesting,
			incident_sqlite::InitializationFailurePoint::AfterFirstPersistentSchemaChange); },
		"injected initialization failure was not surfaced");
	RequireNoProjectSchemaAndVersionZero(path);
	RawDatabase reopened(path, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX);
	Require(ReadPragmaText(reopened.get(), "PRAGMA journal_mode") == "wal",
		"journal_mode=WAL did not persist independently of the rolled-back schema transaction");
}

}

int main(int argc, char** argv) {
	if (argc != 3 || std::string(argv[1]) != "--case") {
		std::cerr << "usage: rs24_incident_sqlite_open_validation_tests --case <name>\n";
		return 2;
	}
	const std::string selected = argv[2];
	const std::vector<std::pair<std::string, void (*)()>> tests = {
		{"initialize_open_reopen", TestInitializeOpenReopen},
		{"missing_no_create", TestMissingPathDoesNotCreate},
		{"nonsqlite_unchanged", TestNonSqliteFileUnchanged},
		{"unsupported_version_unchanged", TestUnsupportedVersionUnchanged},
		{"unexpected_schema_unchanged", TestUnexpectedSchemaUnchanged},
		{"corrupt_sqlite_unchanged", TestCorruptSqliteFileUnchanged},
		{"forced_failure_rollback", TestForcedFailureRollsBackSchema},
		{"validation_failure_precommit_rollback", TestValidationFailureRollsBackBeforeCommit},
		{"journal_mode_persists_after_rollback", TestJournalModeSurvivesTransactionRollback},
	};
	for (const auto& test : tests) {
		if (test.first != selected) continue;
		try {
			test.second();
			std::cout << "PASS " << test.first << '\n';
			return 0;
		} catch (const std::exception& error) {
			std::cerr << "FAIL " << test.first << ": " << error.what() << '\n';
			return 1;
		}
	}
	std::cerr << "unknown test case: " << selected << '\n';
	return 2;
}
