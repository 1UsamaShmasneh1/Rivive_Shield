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
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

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

#ifdef _WIN32
std::wstring QuoteWindowsArgument(const std::wstring& argument) {
	return L"\"" + argument + L"\"";
}

std::string NarrowAscii(const std::wstring& value) {
	std::string result;
	result.reserve(value.size());
	for (const wchar_t character : value) {
		Require(character >= 0 && character <= 0x7f, "test mode argument is not ASCII");
		result.push_back(static_cast<char>(character));
	}
	return result;
}

std::wstring CurrentExecutablePath() {
	std::vector<wchar_t> buffer(32768);
	const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
	Require(length != 0 && length < buffer.size(), "could not determine test executable path");
	return std::wstring(buffer.data(), length);
}

PROCESS_INFORMATION StartOwnedChild(const std::wstring& commandLine) {
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process{};
	std::wstring mutableCommandLine = commandLine;
	Require(CreateProcessW(nullptr, mutableCommandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
		&startup, &process) != 0, "could not start owned Incident SQLite test process");
	return process;
}

void CloseChildHandles(PROCESS_INFORMATION& process) {
	if (process.hThread) CloseHandle(process.hThread);
	if (process.hProcess) CloseHandle(process.hProcess);
	process.hThread = nullptr;
	process.hProcess = nullptr;
}

void StopOwnedChild(PROCESS_INFORMATION& process) {
	if (process.hProcess) {
		DWORD exitCode = STILL_ACTIVE;
		if (GetExitCodeProcess(process.hProcess, &exitCode) && exitCode == STILL_ACTIVE) {
			TerminateProcess(process.hProcess, 99);
			WaitForSingleObject(process.hProcess, 10000);
		}
		CloseChildHandles(process);
	}
}

int RunInitializationWorker(const std::filesystem::path& path, const std::wstring& readyName, const std::wstring& gateName) {
	HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, readyName.c_str());
	HANDLE gate = OpenEventW(SYNCHRONIZE, FALSE, gateName.c_str());
	if (!ready || !gate) {
		if (ready) CloseHandle(ready);
		if (gate) CloseHandle(gate);
		std::cerr << "worker could not open synchronization events\n";
		return 41;
	}
	try {
		const auto identity = TestSchemaIdentity();
		incident_sqlite::InitializeNewForTesting(path, identity, incident_sqlite::kReviewSchemaSqlForTesting,
			incident_sqlite::InitializationFailurePoint::None, [ready, gate] {
				Require(SetEvent(ready) != 0, "worker could not signal pre-COMMIT readiness");
				Require(WaitForSingleObject(gate, 20000) == WAIT_OBJECT_0, "worker commit gate timed out");
			}, true);
		CloseHandle(ready);
		CloseHandle(gate);
		return 0;
	} catch (const std::exception& error) {
		std::cerr << "worker initialization failed: " << error.what() << '\n';
		CloseHandle(ready);
		CloseHandle(gate);
		return 42;
	}
}

int RunConcurrentInitializationWorker(
	const std::filesystem::path& path,
	const std::wstring& readyName,
	const std::wstring& startName,
	const std::wstring& rejectedName) {
	HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, readyName.c_str());
	HANDLE start = OpenEventW(SYNCHRONIZE, FALSE, startName.c_str());
	HANDLE rejected = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, rejectedName.c_str());
	if (!ready || !start || !rejected) {
		if (ready) CloseHandle(ready);
		if (start) CloseHandle(start);
		if (rejected) CloseHandle(rejected);
		std::cerr << "concurrent worker could not open synchronization events\n";
		return 41;
	}
	if (SetEvent(ready) == 0 || WaitForSingleObject(start, 20000) != WAIT_OBJECT_0) {
		std::cerr << "concurrent worker readiness or start synchronization failed\n";
		CloseHandle(ready);
		CloseHandle(start);
		CloseHandle(rejected);
		return 41;
	}
	try {
		const auto identity = TestSchemaIdentity();
		incident_sqlite::InitializeNewForTesting(path, identity, incident_sqlite::kReviewSchemaSqlForTesting,
			incident_sqlite::InitializationFailurePoint::None, [rejected] {
				Require(WaitForSingleObject(rejected, 20000) == WAIT_OBJECT_0,
					"winning worker timed out waiting for the rejected initializer");
			});
		CloseHandle(ready);
		CloseHandle(start);
		CloseHandle(rejected);
		return 0;
	} catch (const std::system_error& error) {
		const auto& code = error.code();
		if (&code.category() == &std::system_category() && code.value() == ERROR_FILE_EXISTS) {
			std::cout << "expected initialization rejection: Windows error=" << code.value() << '\n';
			const bool signaled = SetEvent(rejected) != 0;
			CloseHandle(ready);
			CloseHandle(start);
			CloseHandle(rejected);
			if (!signaled) {
				std::cerr << "rejected worker could not signal the winner\n";
				return 42;
			}
			return 20;
		}
		std::cerr << "concurrent worker received unexpected system error: " << code.value() << ' '
			<< error.what() << '\n';
	} catch (const std::exception& error) {
		std::cerr << "concurrent worker failed: " << error.what() << '\n';
	}
	CloseHandle(ready);
	CloseHandle(start);
	CloseHandle(rejected);
	return 42;
}

void VerifyDatabaseContents(sqlite3* database, int expectedVersion) {
	TestStatement quickCheck(database, "PRAGMA quick_check");
	Require(sqlite3_step(quickCheck.get()) == SQLITE_ROW && sqlite3_column_type(quickCheck.get(), 0) == SQLITE_TEXT &&
		std::string(reinterpret_cast<const char*>(sqlite3_column_text(quickCheck.get(), 0))) == "ok" &&
		sqlite3_step(quickCheck.get()) == SQLITE_DONE, "separate verifier quick_check was not exactly ok");
	TestStatement schemaCount(database,
		"SELECT COUNT(*) FROM sqlite_schema WHERE type='table' AND name NOT LIKE 'sqlite_%'");
	Require(sqlite3_step(schemaCount.get()) == SQLITE_ROW, "separate verifier could not count project tables");
	const int projectTables = sqlite3_column_int(schemaCount.get(), 0);
	Require(sqlite3_step(schemaCount.get()) == SQLITE_DONE, "separate verifier returned multiple table counts");
	Require(expectedVersion == 0 ? projectTables == 0 : projectTables > 0,
		expectedVersion == 0 ? "crash recovery left project tables behind" : "committed schema has no project tables");
	Require(ReadPragmaInt(database, "PRAGMA user_version") == expectedVersion,
		"separate verifier found an unexpected user_version");
	if (expectedVersion == 1) {
		TestStatement versionMarker(database,
			"SELECT singleton, version FROM incident_schema_version ORDER BY singleton");
		Require(sqlite3_step(versionMarker.get()) == SQLITE_ROW &&
			sqlite3_column_type(versionMarker.get(), 0) == SQLITE_INTEGER &&
			sqlite3_column_type(versionMarker.get(), 1) == SQLITE_INTEGER &&
			sqlite3_column_int64(versionMarker.get(), 0) == 1 &&
			sqlite3_column_int64(versionMarker.get(), 1) == 1,
			"committed database does not contain exactly the expected schema identity row");
		Require(sqlite3_step(versionMarker.get()) == SQLITE_DONE,
			"committed database contains extra schema identity rows");
	}
	Require(ReadPragmaText(database, "PRAGMA journal_mode") == "wal",
		"separate verifier found unexpected journal_mode");
}

int VerifyDatabaseInSeparateProcess(const std::filesystem::path& path, int expectedVersion) {
	try {
		if (expectedVersion == 1) {
			const auto identity = TestSchemaIdentity();
			auto validated = incident_sqlite::OpenExisting(path, identity);
			Require(sqlite3_db_readonly(validated.nativeHandle(), "main") == 0,
				"validated connection is not writable");
			Require(ReadPragmaInt(validated.nativeHandle(), "PRAGMA foreign_keys") == 1,
				"foreign_keys was not enabled on validated open");
			Require(ReadPragmaInt(validated.nativeHandle(), "PRAGMA synchronous") == 2,
				"synchronous FULL was not selected on validated open");
			VerifyDatabaseContents(validated.nativeHandle(), expectedVersion);
		} else {
			RawDatabase database(path, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX);
			VerifyDatabaseContents(database.get(), expectedVersion);
		}
		const std::filesystem::path walPath(path.wstring() + L"-wal");
		const bool walExists = std::filesystem::exists(walPath);
		const auto walBytes = walExists ? std::filesystem::file_size(walPath) : 0;
		if (expectedVersion == 0) {
			Require(walExists && walBytes > 32, "crash test did not preserve uncommitted WAL frames for recovery inspection");
		}
		std::cout << "WAL inspection: journal_mode=wal, sidecar=" << (walExists ? "present" : "absent")
			<< ", bytes=" << walBytes << '\n';
		return 0;
	} catch (const std::exception& error) {
		std::cerr << "separate verifier failed: " << error.what() << '\n';
		return 43;
	}
}

int RunVerifierProcess(const std::wstring& executable, const std::filesystem::path& path, int expectedVersion) {
	const std::wstring mode = expectedVersion == 0 ? L"--verify-uncommitted" : L"--verify-committed";
	PROCESS_INFORMATION verifier = StartOwnedChild(QuoteWindowsArgument(executable) + L" " + mode + L" " +
		QuoteWindowsArgument(path.wstring()));
	const DWORD waitResult = WaitForSingleObject(verifier.hProcess, 10000);
	DWORD exitCode = STILL_ACTIVE;
	if (waitResult == WAIT_OBJECT_0) GetExitCodeProcess(verifier.hProcess, &exitCode);
	else StopOwnedChild(verifier);
	CloseChildHandles(verifier);
	Require(waitResult == WAIT_OBJECT_0, "separate verification process timed out");
	Require(exitCode == 0, "separate verification process rejected recovered database state");
	return 0;
}

void RunCrashBoundaryTest(const std::wstring& executable, bool allowCommit) {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "crash-boundary.sqlite";
	const std::wstring suffix = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
	const std::wstring readyName = L"Local\\RS24-incident-ready-" + suffix;
	const std::wstring gateName = L"Local\\RS24-incident-gate-" + suffix;
	HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, readyName.c_str());
	HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, gateName.c_str());
	Require(ready != nullptr && gate != nullptr, "could not create named pre-COMMIT events");
	PROCESS_INFORMATION worker{};
	try {
		const std::wstring command = QuoteWindowsArgument(executable) + L" --worker " +
			QuoteWindowsArgument(path.wstring()) + L" " + QuoteWindowsArgument(readyName) + L" " + QuoteWindowsArgument(gateName);
		worker = StartOwnedChild(command);
		Require(WaitForSingleObject(ready, 15000) == WAIT_OBJECT_0,
			"worker did not reach validated pre-COMMIT synchronization point");
		if (allowCommit) {
			Require(SetEvent(gate) != 0, "could not release worker to COMMIT");
			Require(WaitForSingleObject(worker.hProcess, 15000) == WAIT_OBJECT_0,
				"worker did not finish its successful COMMIT");
			DWORD exitCode = STILL_ACTIVE;
			Require(GetExitCodeProcess(worker.hProcess, &exitCode) != 0 && exitCode == 0,
				"worker failed after being released to COMMIT");
		} else {
			DWORD workerExitCode = STILL_ACTIVE;
			Require(GetExitCodeProcess(worker.hProcess, &workerExitCode) != 0 && workerExitCode == STILL_ACTIVE,
				"pre-COMMIT worker exited before forced termination");
			Require(TerminateProcess(worker.hProcess, 98) != 0,
				"could not abruptly terminate the owned pre-COMMIT worker");
			Require(WaitForSingleObject(worker.hProcess, 10000) == WAIT_OBJECT_0,
				"terminated worker process did not exit before the bounded wait");
			Require(GetExitCodeProcess(worker.hProcess, &workerExitCode) != 0 && workerExitCode == 98,
				"terminated worker process did not report exit code 98");
		}
		CloseChildHandles(worker);
		RunVerifierProcess(executable, path, allowCommit ? 1 : 0);
	} catch (...) {
		StopOwnedChild(worker);
		CloseHandle(ready);
		CloseHandle(gate);
		throw;
	}
	CloseHandle(ready);
	CloseHandle(gate);
}

class OwnedEvent final {
public:
	explicit OwnedEvent(HANDLE handle) : handle_(handle) {}
	~OwnedEvent() { if (handle_) CloseHandle(handle_); }
	OwnedEvent(const OwnedEvent&) = delete;
	OwnedEvent& operator=(const OwnedEvent&) = delete;
	HANDLE get() const noexcept { return handle_; }
private:
	HANDLE handle_;
};

OwnedEvent CreateUniqueManualResetEvent(const std::wstring& name) {
	SetLastError(ERROR_SUCCESS);
	HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
	Require(handle != nullptr, "could not create concurrent initialization event");
	if (GetLastError() == ERROR_ALREADY_EXISTS) {
		CloseHandle(handle);
		throw std::runtime_error("concurrent initialization event name was not unique");
	}
	return OwnedEvent(handle);
}

void RunConcurrentInitializeNewTest(const std::wstring& executable) {
	TemporaryDirectory temporary;
	const auto path = temporary.path() / "concurrent-new-incident.sqlite";
	std::random_device random;
	const std::wstring suffix = std::to_wstring(GetCurrentProcessId()) + L"-" +
		std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(random());
	const std::wstring prefix = L"Local\\RS24-incident-concurrent-" + suffix + L"-";
	const std::wstring readyNameA = prefix + L"ready-a";
	const std::wstring readyNameB = prefix + L"ready-b";
	const std::wstring startName = prefix + L"start";
	const std::wstring rejectedName = prefix + L"rejected";
	OwnedEvent readyA = CreateUniqueManualResetEvent(readyNameA);
	OwnedEvent readyB = CreateUniqueManualResetEvent(readyNameB);
	OwnedEvent start = CreateUniqueManualResetEvent(startName);
	OwnedEvent rejected = CreateUniqueManualResetEvent(rejectedName);
	PROCESS_INFORMATION workers[2]{};
	try {
		const auto workerCommand = [&](const std::wstring& readyName) {
			return QuoteWindowsArgument(executable) + L" --concurrent-init-worker " +
				QuoteWindowsArgument(path.wstring()) + L" " + QuoteWindowsArgument(readyName) + L" " +
				QuoteWindowsArgument(startName) + L" " + QuoteWindowsArgument(rejectedName);
		};
		workers[0] = StartOwnedChild(workerCommand(readyNameA));
		workers[1] = StartOwnedChild(workerCommand(readyNameB));
		Require(workers[0].dwProcessId != workers[1].dwProcessId, "concurrent workers do not have distinct process IDs");
		const HANDLE readinessEvents[] = { readyA.get(), readyB.get() };
		Require(WaitForMultipleObjects(2, readinessEvents, TRUE, 15000) == WAIT_OBJECT_0,
			"both concurrent workers did not signal readiness before initialization");
		Require(SetEvent(start.get()) != 0, "could not release both concurrent workers");
		const HANDLE workerProcesses[] = { workers[0].hProcess, workers[1].hProcess };
		Require(WaitForMultipleObjects(2, workerProcesses, TRUE, 20000) == WAIT_OBJECT_0,
			"concurrent initialization workers did not both exit before timeout");
		DWORD exitCodes[2] = { STILL_ACTIVE, STILL_ACTIVE };
		Require(GetExitCodeProcess(workers[0].hProcess, &exitCodes[0]) != 0 &&
			GetExitCodeProcess(workers[1].hProcess, &exitCodes[1]) != 0,
			"could not read concurrent worker exit codes");
		const bool firstWon = exitCodes[0] == 0 && exitCodes[1] == 20;
		const bool secondWon = exitCodes[0] == 20 && exitCodes[1] == 0;
		Require(firstWon || secondWon, "workers did not produce exactly one success and one expected rejection");
		std::cout << "concurrent workers: pid_a=" << workers[0].dwProcessId << " exit_a=" << exitCodes[0]
			<< " pid_b=" << workers[1].dwProcessId << " exit_b=" << exitCodes[1]
			<< " Windows_error=" << ERROR_FILE_EXISTS << '\n';
		std::cout << "initializer outcomes: successful=1 expected_rejected=1\n";
		CloseChildHandles(workers[0]);
		CloseChildHandles(workers[1]);
		RunVerifierProcess(executable, path, 1);
		std::cout << "independent verification: PASS user_version=1 identity_row=(1,1) schema=exact quick_check=ok foreign_key_check=0 journal_mode=wal\n";
		std::cout << "RS24_INIT_RESULT created=1 rejected_existing=1 verified=1\n";
	} catch (...) {
		StopOwnedChild(workers[0]);
		StopOwnedChild(workers[1]);
		throw;
	}
}
#endif

int RunSelectedCase(const std::string& selected
#ifdef _WIN32
	, const std::wstring& executable
#endif
) {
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
#ifdef _WIN32
	try {
		if (selected == "crash_before_commit_recovery") RunCrashBoundaryTest(executable, false);
		else if (selected == "commit_survives_reopen") RunCrashBoundaryTest(executable, true);
		else if (selected == "concurrent_initialize_new") RunConcurrentInitializeNewTest(executable);
		else {
			std::cerr << "unknown test case: " << selected << '\n';
			return 2;
		}
		std::cout << "PASS " << selected << '\n';
		return 0;
	} catch (const std::exception& error) {
		std::cerr << "FAIL " << selected << ": " << error.what() << '\n';
		return 1;
	}
#else
	std::cerr << "unknown test case: " << selected << '\n';
	return 2;
#endif
}

}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
	if (argc == 6 && std::wstring(argv[1]) == L"--concurrent-init-worker") {
		return RunConcurrentInitializationWorker(std::filesystem::path(argv[2]), argv[3], argv[4], argv[5]);
	}
	if (argc == 5 && std::wstring(argv[1]) == L"--worker") {
		return RunInitializationWorker(std::filesystem::path(argv[2]), argv[3], argv[4]);
	}
	if (argc == 3 && (std::wstring(argv[1]) == L"--verify-uncommitted" || std::wstring(argv[1]) == L"--verify-committed")) {
		const int expectedVersion = std::wstring(argv[1]) == L"--verify-uncommitted" ? 0 : 1;
		return VerifyDatabaseInSeparateProcess(std::filesystem::path(argv[2]), expectedVersion);
	}
	if (argc != 3 || std::wstring(argv[1]) != L"--case") {
		std::cerr << "usage: rs24_incident_sqlite_open_validation_tests --case <name>\n";
		return 2;
	}
	const std::wstring caseName(argv[2]);
	return RunSelectedCase(NarrowAscii(caseName), CurrentExecutablePath());
}
#else
int main(int argc, char** argv) {
	if (argc != 3 || std::string(argv[1]) != "--case") {
		std::cerr << "usage: rs24_incident_sqlite_open_validation_tests --case <name>\n";
		return 2;
	}
	return RunSelectedCase(argv[2]);
}
#endif
