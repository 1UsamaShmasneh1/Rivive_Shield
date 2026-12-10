#include "p3_draft.hpp"
#include "BookingBackend/SqliteBookingRepositoryTestHooks.h"

#include <sqlite3.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace fs = std::filesystem;
using namespace rivive::p3_draft;

namespace {
constexpr char kExpectedSourceId[] =
	"2026-10-16 14:45:20 555e07ef33f69a0957d24d8e555b702464a131d6f1607f4c3c1e4551e8e6ca76";

void require(bool condition, const char* message) {
	if (!condition) {
		throw std::runtime_error(message);
	}
}

template<class T>
bool isError(const Result<T>& result, ErrorCode code) {
	return std::holds_alternative<Error>(result) && std::get<Error>(result).code == code;
}

class Fixture final {
public:
	Fixture() {
		const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
		root_ = fs::temp_directory_path() / ("rs24-booking-" + std::to_string(unique));
		require(fs::create_directory(root_), "test fixture directory already exists");
		database_ = root_ / "booking.sqlite";
	}
	~Fixture() {
#ifdef _WIN32
		char* keepFixtures = nullptr;
		size_t environmentLength = 0;
		_dupenv_s(&keepFixtures, &environmentLength, "RS24_KEEP_TEST_FIXTURES");
		const bool keep = keepFixtures != nullptr;
		std::free(keepFixtures);
#else
		const bool keep = std::getenv("RS24_KEEP_TEST_FIXTURES") != nullptr;
#endif
		if (keep) {
			std::cout << "Retained owned fixture: " << root_.string() << '\n';
			return;
		}
		std::error_code error;
		fs::remove_all(root_, error);
		if (error) {
			std::cerr << "Could not remove owned test fixture " << root_.string()
					  << ": " << error.message() << '\n';
		}
	}
	const fs::path& database() const { return database_; }
	std::string databaseString() const { return database_.string(); }

private:
	fs::path root_;
	fs::path database_;
};

void execSql(const fs::path& path, const char* sql) {
	sqlite3* database = nullptr;
	require(sqlite3_open_v2(path.string().c_str(), &database, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK,
			"test SQLite open failed");
	char* error = nullptr;
	const int result = sqlite3_exec(database, sql, nullptr, nullptr, &error);
	const std::string message = error == nullptr ? "test SQL failed" : error;
	sqlite3_free(error);
	sqlite3_close(database);
	require(result == SQLITE_OK, message.c_str());
}

bool hasBooking(const fs::path& path, const char* id) {
	sqlite3* database = nullptr;
	require(sqlite3_open_v2(path.string().c_str(), &database, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK,
			"test SQLite read open failed");
	sqlite3_stmt* statement = nullptr;
	require(sqlite3_prepare_v2(database, "SELECT 1 FROM bookings WHERE request_id=?1;", -1,
							   &statement, nullptr) == SQLITE_OK,
			"test SQLite read prepare failed");
	sqlite3_bind_text(statement, 1, id, -1, SQLITE_TRANSIENT);
	const int result = sqlite3_step(statement);
	sqlite3_finalize(statement);
	sqlite3_close(database);
	require(result == SQLITE_ROW || result == SQLITE_DONE, "test SQLite read failed");
	return result == SQLITE_ROW;
}

void createStore(const Fixture& fixture) {
	SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(2000),
										SqliteOpenMode::InitializeNew});
	execSql(fixture.database(), "INSERT INTO rooms(id,name) VALUES('room-a','Room A'),('room-b','Room B');");
}

BookingRequest request(std::string id, std::string room = "room-a", std::int64_t start = 1000,
					   std::int64_t end = 2000, std::string label = "Demo") {
	return {std::move(id), std::move(room),
			{UtcTime(std::chrono::milliseconds(start)), UtcTime(std::chrono::milliseconds(end))},
			std::move(label)};
}

BookingCreateResult create(SqliteBookingRepository& repository, const BookingRequest& booking) {
	auto result = repository.createIfAvailable(booking, UtcTime(std::chrono::milliseconds(100)));
	require(std::holds_alternative<BookingCreateResult>(result), "booking create was not successful");
	return std::get<BookingCreateResult>(std::move(result));
}

void testCreationAndReopen() {
	Fixture fixture;
	createStore(fixture);
	{
		SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(2000),
											SqliteOpenMode::OpenExisting});
		auto created = create(repository, request("first"));
		require(created.created && created.booking.version == 1, "new booking receipt mismatch");
		auto rooms = repository.listRooms();
		require(std::holds_alternative<std::vector<Room>>(rooms) && std::get<std::vector<Room>>(rooms).size() == 2,
				"room listing mismatch");
	}
	SqliteBookingRepository reopened({fixture.databaseString(), std::chrono::milliseconds(2000),
									  SqliteOpenMode::OpenExisting});
	const auto snapshot = reopened.snapshot();
	require(std::holds_alternative<BookingSnapshot>(snapshot), "reopened snapshot failed");
	const auto& bookings = std::get<BookingSnapshot>(snapshot).bookings;
	require(bookings.size() == 1 && bookings.front().id == "first" &&
			bookings.front().createdAt.time_since_epoch().count() == 100,
			"reopened booking differs from committed booking");
}

void testInitializeNewPreservesExistingFiles() {
	Fixture databaseFixture;
	const std::string databaseContents = "existing database must remain untouched";
	{
		std::ofstream existing(databaseFixture.database(), std::ios::binary);
		existing << databaseContents;
	}
	bool existingDatabaseRejected = false;
	try {
		SqliteBookingRepository repository({databaseFixture.databaseString(), std::chrono::milliseconds(100),
											SqliteOpenMode::InitializeNew});
	} catch (const std::runtime_error&) {
		existingDatabaseRejected = true;
	}
	std::ifstream databaseInput(databaseFixture.database(), std::ios::binary);
	const std::string preservedDatabase((std::istreambuf_iterator<char>(databaseInput)), {});
	require(existingDatabaseRejected && preservedDatabase == databaseContents,
			"InitializeNew modified an existing database file");

	Fixture sidecarFixture;
	const auto verifyExistingSidecar = [&sidecarFixture](const char* suffix, const char* contents) {
		const fs::path sidecarPath(sidecarFixture.databaseString() + suffix);
		{
			std::ofstream existingSidecar(sidecarPath, std::ios::binary);
			existingSidecar << contents;
		}
		bool existingSidecarRejected = false;
		try {
			SqliteBookingRepository repository({sidecarFixture.databaseString(), std::chrono::milliseconds(100),
												SqliteOpenMode::InitializeNew});
		} catch (const std::runtime_error&) {
			existingSidecarRejected = true;
		}
		std::ifstream sidecarInput(sidecarPath, std::ios::binary);
		const std::string preservedSidecar((std::istreambuf_iterator<char>(sidecarInput)), {});
		require(existingSidecarRejected && preservedSidecar == contents,
				"InitializeNew modified an existing SQLite sidecar");
	};
	verifyExistingSidecar("-wal", "existing WAL sidecar must remain untouched");
	verifyExistingSidecar("-shm", "existing SHM sidecar must remain untouched");
}

void testInitializeNewFailurePreservesOwnedFile() {
	Fixture fixture;
	sqlite_booking_test::failInitializeAfterOpen = true;
	bool initializationFailed = false;
	try {
		SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(100),
											SqliteOpenMode::InitializeNew});
	} catch (const std::runtime_error&) {
		initializationFailed = true;
	}
	require(initializationFailed, "injected initialization failure was not reported");
	require(fs::is_regular_file(fixture.database()),
			"failed initialization removed a file created by its exclusive reservation");
	bool retryRejected = false;
	try {
		SqliteBookingRepository retry({fixture.databaseString(), std::chrono::milliseconds(100),
											SqliteOpenMode::InitializeNew});
	} catch (const std::runtime_error&) {
		retryRejected = true;
	}
	require(retryRejected, "retry replaced the database left by failed initialization");
}

void testConcurrentInitializeNew() {
	Fixture fixture;
	std::mutex mutex;
	std::condition_variable changed;
	int ready = 0;
	bool release = false;
	int successes = 0;
	int failures = 0;
	auto contender = [&] {
		{
			std::unique_lock<std::mutex> lock(mutex);
			++ready;
			changed.notify_all();
			changed.wait(lock, [&] { return release; });
		}
		try {
			SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(1000),
											SqliteOpenMode::InitializeNew});
			std::lock_guard<std::mutex> lock(mutex);
			++successes;
		} catch (const std::runtime_error&) {
			std::lock_guard<std::mutex> lock(mutex);
			++failures;
		}
	};
	std::thread first(contender);
	std::thread second(contender);
	{
		std::unique_lock<std::mutex> lock(mutex);
		changed.wait(lock, [&] { return ready == 2; });
		release = true;
	}
	changed.notify_all();
	first.join();
	second.join();
	require(successes == 1 && failures == 1,
			"concurrent InitializeNew calls did not produce exactly one creator");
	SqliteBookingRepository existing({fixture.databaseString(), std::chrono::milliseconds(1000),
									  SqliteOpenMode::OpenExisting});
}

void testOpenModesAndCorruption() {
	Fixture fixture;
	bool missingRejected = false;
	try {
		SqliteBookingRepository missing({fixture.databaseString(), std::chrono::milliseconds(100),
										 SqliteOpenMode::OpenExisting});
	} catch (const std::runtime_error&) {
		missingRejected = true;
	}
	require(missingRejected && !fs::exists(fixture.database()), "OpenExisting created a missing database");

	{
		std::ofstream corrupt(fixture.database(), std::ios::binary);
		corrupt << "synthetic corrupt database fixture";
	}
	bool corruptRejected = false;
	try {
		SqliteBookingRepository corrupt({fixture.databaseString(), std::chrono::milliseconds(100),
										 SqliteOpenMode::OpenExisting});
	} catch (const std::runtime_error&) {
		corruptRejected = true;
	}
	require(corruptRejected, "corrupt database was accepted");
	std::ifstream preserved(fixture.database(), std::ios::binary);
	const std::string contents((std::istreambuf_iterator<char>(preserved)), {});
	require(contents == "synthetic corrupt database fixture", "corrupt database was modified");

	bool existingRejected = false;
	try {
		SqliteBookingRepository initialize({fixture.databaseString(), std::chrono::milliseconds(100),
											SqliteOpenMode::InitializeNew});
	} catch (const std::runtime_error&) {
		existingRejected = true;
	}
	require(existingRejected, "InitializeNew accepted an existing corrupt database");
}

void testSchemaCompatibility() {
	Fixture fixture;
	createStore(fixture);
	execSql(fixture.database(), "PRAGMA user_version=9;");
	bool wrongVersionRejected = false;
	try {
		SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(100),
											SqliteOpenMode::OpenExisting});
	} catch (const std::runtime_error&) {
		wrongVersionRejected = true;
	}
	require(wrongVersionRejected, "unsupported schema version was accepted");
	sqlite3* versionCheck = nullptr;
	require(sqlite3_open_v2(fixture.databaseString().c_str(), &versionCheck, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK,
			"version preservation read open failed");
	sqlite3_stmt* versionStatement = nullptr;
	require(sqlite3_prepare_v2(versionCheck, "PRAGMA user_version;", -1, &versionStatement, nullptr) == SQLITE_OK &&
			sqlite3_step(versionStatement) == SQLITE_ROW && sqlite3_column_int(versionStatement, 0) == 9,
			"unsupported schema version was modified");
	sqlite3_finalize(versionStatement);
	sqlite3_close(versionCheck);

	Fixture mismatch;
	{
		SqliteBookingRepository repository({mismatch.databaseString(), std::chrono::milliseconds(2000),
											SqliteOpenMode::InitializeNew});
	}
	execSql(mismatch.database(), "DROP TRIGGER prevent_booking_overlap; PRAGMA user_version=1;");
	bool mismatchedSchemaRejected = false;
	try {
		SqliteBookingRepository repository({mismatch.databaseString(), std::chrono::milliseconds(100),
											SqliteOpenMode::OpenExisting});
	} catch (const std::runtime_error&) {
		mismatchedSchemaRejected = true;
	}
	require(mismatchedSchemaRejected, "incompatible schema was accepted");
}

void testIdempotencyAndConflict() {
	Fixture fixture;
	createStore(fixture);
	SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(2000),
										SqliteOpenMode::OpenExisting});
	const auto originalRequest = request("same-id");
	const auto first = create(repository, originalRequest);
	const auto retry = repository.createIfAvailable(originalRequest, UtcTime(std::chrono::milliseconds(900)));
	require(std::holds_alternative<BookingCreateResult>(retry), "identical retry failed");
	const auto& retried = std::get<BookingCreateResult>(retry);
	require(!retried.created && retried.booking.createdAt == first.booking.createdAt &&
			retried.booking.version == first.booking.version, "retry did not return original result");

	auto changed = originalRequest;
	changed.syntheticLabel = "changed";
	const auto conflict = repository.createIfAvailable(changed, UtcTime{});
	require(isError(conflict, ErrorCode::Conflict), "changed request ID payload was not rejected");
	const auto snapshot = repository.snapshot();
	require(std::holds_alternative<BookingSnapshot>(snapshot) &&
			std::get<BookingSnapshot>(snapshot).bookings.size() == 1,
			"conflicting retry mutated the booking store");
}

void testOverlapAdjacencyAndRooms() {
	Fixture fixture;
	createStore(fixture);
	SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(2000),
											SqliteOpenMode::OpenExisting});
	create(repository, request("first"));
	auto overlap = repository.createIfAvailable(request("overlap", "room-a", 1500, 2500), UtcTime{});
	require(isError(overlap, ErrorCode::OverlapRejected), "overlapping interval was accepted");
	require(create(repository, request("adjacent", "room-a", 2000, 3000)).created,
			"adjacent interval was rejected");
	require(create(repository, request("other-room", "room-b", 1000, 2000)).created,
			"independent room booking was rejected");
	auto invalid = repository.createIfAvailable(request("bad-time", "room-b", 2000, 2000), UtcTime{});
	require(isError(invalid, ErrorCode::InvalidArgument), "empty interval was accepted");
	auto missingRoom = repository.createIfAvailable(request("missing-room", "unknown"), UtcTime{});
	require(isError(missingRoom, ErrorCode::NotFound), "unknown room was accepted");
}

void testBookingInputLimits() {
	Fixture fixture;
	createStore(fixture);
	SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(2000),
											SqliteOpenMode::OpenExisting});
	const std::string emoji("\xF0\x9F\x98\x80", 4);
	require(create(repository, request("emoji-label", "room-a", 1000, 2000, emoji)).created,
			"one multi-byte Unicode scalar was rejected");
	const std::string maxId(128, 'i');
	require(create(repository, request(maxId, "room-b", 1000, 2000)).created,
			"128-scalar request ID was rejected");
	const std::string longId(129, 'i');
	const auto tooLong = repository.createIfAvailable(request(longId, "room-b", 2000, 3000), UtcTime{});
	require(isError(tooLong, ErrorCode::InvalidArgument), "129-scalar request ID was accepted");
	const std::string invalidUtf8("\xC0\xAF", 2);
	const auto malformed = repository.createIfAvailable(request(invalidUtf8, "room-b", 2000, 3000), UtcTime{});
	require(isError(malformed, ErrorCode::InvalidArgument), "invalid UTF-8 request ID was accepted");
}

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& value) {
	const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
											static_cast<int>(value.size()), nullptr, 0);
	require(length > 0, "UTF-8 conversion failed");
	std::wstring result(static_cast<std::size_t>(length), L'\0');
	require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
								static_cast<int>(value.size()), result.data(), length) == length,
			"UTF-8 conversion failed");
	return result;
}

std::wstring quote(const std::wstring& argument) {
	return L"\"" + argument + L"\"";
}

void runContender(const std::string& database, const std::string& gateName, const std::string& readyName,
				  const std::string& bookingId) {
	HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, utf8ToWide(readyName).c_str());
	HANDLE gate = OpenEventW(SYNCHRONIZE, FALSE, utf8ToWide(gateName).c_str());
	require(ready != nullptr && gate != nullptr, "contender synchronization event open failed");
	SqliteBookingRepository repository({database, std::chrono::milliseconds(2000), SqliteOpenMode::OpenExisting});
	SetEvent(ready);
	const DWORD wait = WaitForSingleObject(gate, 10000);
	CloseHandle(ready);
	CloseHandle(gate);
	require(wait == WAIT_OBJECT_0, "contender barrier timed out");
	auto result = repository.createIfAvailable(request(bookingId), UtcTime(std::chrono::milliseconds(1)));
	if (std::holds_alternative<BookingCreateResult>(result)) {
		return;
	}
	if (std::get<Error>(result).code == ErrorCode::OverlapRejected) {
		std::exit(20);
	}
	throw std::runtime_error("unexpected competing writer result");
}

PROCESS_INFORMATION startChild(const std::wstring& commandLine) {
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process{};
	std::wstring mutableCommandLine = commandLine;
	require(CreateProcessW(nullptr, mutableCommandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
						   &startup, &process) != 0,
			"could not start owned test child process");
	return process;
}

void stopOwnedChild(PROCESS_INFORMATION& process) {
	if (process.hProcess != nullptr) {
		TerminateProcess(process.hProcess, 99);
		WaitForSingleObject(process.hProcess, 5000);
		CloseHandle(process.hThread);
		CloseHandle(process.hProcess);
		process.hThread = nullptr;
		process.hProcess = nullptr;
	}
}

void testTwoProcesses(const std::wstring& executable) {
	Fixture fixture;
	createStore(fixture);
	const std::string suffix = std::to_string(GetCurrentProcessId()) + "-" +
							   std::to_string(GetTickCount64());
	const std::string gateName = "Local\\RS24-gate-" + suffix;
	const std::string readyOneName = "Local\\RS24-ready-1-" + suffix;
	const std::string readyTwoName = "Local\\RS24-ready-2-" + suffix;
	HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, utf8ToWide(gateName).c_str());
	HANDLE readyOne = CreateEventW(nullptr, TRUE, FALSE, utf8ToWide(readyOneName).c_str());
	HANDLE readyTwo = CreateEventW(nullptr, TRUE, FALSE, utf8ToWide(readyTwoName).c_str());
	require(gate != nullptr && readyOne != nullptr && readyTwo != nullptr, "could not create process barriers");

	const std::wstring exe = quote(executable);
	const std::wstring db = quote(utf8ToWide(fixture.databaseString()));
	const std::wstring gateArg = quote(utf8ToWide(gateName));
	const std::wstring oneReady = quote(utf8ToWide(readyOneName));
	const std::wstring twoReady = quote(utf8ToWide(readyTwoName));
	PROCESS_INFORMATION first{};
	PROCESS_INFORMATION second{};
	try {
		first = startChild(exe + L" --contend " + db + L" " + gateArg + L" " + oneReady + L" contender-one");
		second = startChild(exe + L" --contend " + db + L" " + gateArg + L" " + twoReady + L" contender-two");
		require(WaitForSingleObject(readyOne, 10000) == WAIT_OBJECT_0 &&
				WaitForSingleObject(readyTwo, 10000) == WAIT_OBJECT_0,
				"contenders did not reach the barrier");
		SetEvent(gate);
		require(WaitForSingleObject(first.hProcess, 10000) == WAIT_OBJECT_0 &&
				WaitForSingleObject(second.hProcess, 10000) == WAIT_OBJECT_0,
				"competing writer process timed out");
		DWORD firstCode = 0;
		DWORD secondCode = 0;
		GetExitCodeProcess(first.hProcess, &firstCode);
		GetExitCodeProcess(second.hProcess, &secondCode);
		require((firstCode == 0 && secondCode == 20) || (firstCode == 20 && secondCode == 0),
				"two-process overlap did not produce exactly one winner");
		CloseHandle(first.hThread);
		CloseHandle(first.hProcess);
		CloseHandle(second.hThread);
		CloseHandle(second.hProcess);
		first.hProcess = second.hProcess = nullptr;
	} catch (...) {
		stopOwnedChild(first);
		stopOwnedChild(second);
		CloseHandle(gate);
		CloseHandle(readyOne);
		CloseHandle(readyTwo);
		throw;
	}
	CloseHandle(gate);
	CloseHandle(readyOne);
	CloseHandle(readyTwo);
	SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(2000),
										SqliteOpenMode::OpenExisting});
	const auto snapshot = repository.snapshot();
	require(std::holds_alternative<BookingSnapshot>(snapshot) &&
			std::get<BookingSnapshot>(snapshot).bookings.size() == 1,
			"competing process writes left an invalid booking count");
}

void testCrashChild(const std::string& database, const std::string& eventName, bool commitBeforeSignal) {
	HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, utf8ToWide(eventName).c_str());
	require(event != nullptr, "crash fixture event open failed");
	sqlite3* connection = nullptr;
	require(sqlite3_open_v2(database.c_str(), &connection, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK,
			"crash fixture connection open failed");
	const char* sql = "BEGIN IMMEDIATE; INSERT INTO bookings VALUES('crash-row','room-a',4000,5000,'crash',1,1);";
	require(sqlite3_exec(connection, sql, nullptr, nullptr, nullptr) == SQLITE_OK,
			"crash fixture insert failed");
	if (commitBeforeSignal) {
		require(sqlite3_exec(connection, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK,
				"crash fixture commit failed");
	}
	SetEvent(event);
	WaitForSingleObject(event, INFINITE);
	sqlite3_close(connection);
	CloseHandle(event);
}

void testCrash(const std::wstring& executable, bool commitBeforeSignal) {
	Fixture fixture;
	createStore(fixture);
	const std::string eventName = "Local\\RS24-crash-" +
								  std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64());
	HANDLE event = CreateEventW(nullptr, TRUE, FALSE, utf8ToWide(eventName).c_str());
	require(event != nullptr, "could not create crash fixture event");
	const std::wstring command = quote(executable) + L" --crash " +
		quote(utf8ToWide(fixture.databaseString())) + L" " + quote(utf8ToWide(eventName)) +
		(commitBeforeSignal ? L" committed" : L" uncommitted");
	PROCESS_INFORMATION child = startChild(command);
	try {
		require(WaitForSingleObject(event, 10000) == WAIT_OBJECT_0, "crash child did not reach commit barrier");
		require(TerminateProcess(child.hProcess, 99) != 0, "could not terminate owned crash fixture child");
		require(WaitForSingleObject(child.hProcess, 10000) == WAIT_OBJECT_0, "owned crash fixture child exit timed out");
		CloseHandle(child.hThread);
		CloseHandle(child.hProcess);
		child.hProcess = nullptr;
	} catch (...) {
		stopOwnedChild(child);
		CloseHandle(event);
		throw;
	}
	CloseHandle(event);
	SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(2000),
										SqliteOpenMode::OpenExisting});
	require(hasBooking(fixture.database(), "crash-row") == commitBeforeSignal,
			"crash boundary changed the expected durable row state");
}
#endif

void testBusyTimeout() {
	Fixture fixture;
	createStore(fixture);
	{
    SqliteBookingRepository repository({
        fixture.databaseString(), std::chrono::milliseconds(5000),
        SqliteOpenMode::OpenExisting});
    (void)repository;
}
for (const int timeout : {-1, 5001}) {
    bool rejected = false;
    try {
        SqliteBookingRepository repository({
            fixture.databaseString(), std::chrono::milliseconds(timeout),
            SqliteOpenMode::OpenExisting});
        (void)repository;
    } catch (const std::runtime_error& error) {
        rejected = std::string(error.what()) == "invalid SQLite configuration";
    }
    require(rejected, "invalid SQLite busy timeout was not rejected");
}
	sqlite3* lock = nullptr;
	require(sqlite3_open_v2(fixture.databaseString().c_str(), &lock, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK,
			"busy test lock connection open failed");
	require(sqlite3_exec(lock, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) == SQLITE_OK,
			"busy test could not acquire write lock");
	SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(150),
										SqliteOpenMode::OpenExisting});
	const auto start = std::chrono::steady_clock::now();
	const auto result = repository.createIfAvailable(request("busy"), UtcTime{});
	const auto elapsed = std::chrono::steady_clock::now() - start;
	sqlite3_exec(lock, "ROLLBACK;", nullptr, nullptr, nullptr);
	sqlite3_close(lock);
	require(isError(result, ErrorCode::Busy), "locked database did not report Busy");
	require(elapsed >= std::chrono::milliseconds(100) && elapsed < std::chrono::seconds(3),
			"SQLite busy timeout was not bounded as configured");
}

void testRollback() {
	Fixture fixture;
	createStore(fixture);
	SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(2000),
										SqliteOpenMode::OpenExisting});
	sqlite_booking_test::failAfterInsert = true;
	const auto result = repository.createIfAvailable(request("rolled-back"), UtcTime{});
	require(isError(result, ErrorCode::StorageUnavailable), "pre-commit failure did not report storage error");
	require(!hasBooking(fixture.database(), "rolled-back"), "pre-commit failure left a partial booking");
	require(create(repository, request("rolled-back")).created, "transaction was not reusable after rollback");
}

void testUncertainReceipt() {
	Fixture fixture;
	createStore(fixture);
	SqliteBookingRepository repository({fixture.databaseString(), std::chrono::milliseconds(2000),
										SqliteOpenMode::OpenExisting});
	sqlite_booking_test::uncertainAfterCommit = true;
	const auto result = repository.createIfAvailable(request("uncertain"), UtcTime{});
	require(isError(result, ErrorCode::OutcomeUncertain), "test uncertainty seam did not report uncertainty");
	const auto snapshot = repository.snapshot();
	require(std::holds_alternative<BookingSnapshot>(snapshot) &&
			std::get<BookingSnapshot>(snapshot).bookings.size() == 1,
			"committed row was not available for uncertainty reconciliation");
}

void testSourceIdentity() {
	require(sqlite3_libversion_number() == 3054001, "SQLite version pin mismatch");
	require(sqlite3_stricmp(sqlite3_sourceid(), kExpectedSourceId) == 0, "SQLite source identity mismatch");
	require(sizeof(void*) == 8, "test process is not x64");
}

void runCase(const std::string& name, const std::wstring& executable) {
	if (name == "booking_creation_reopen") return testCreationAndReopen();
	if (name == "booking_initialize_new_existing_files") return testInitializeNewPreservesExistingFiles();
	if (name == "booking_initialize_new_failure") return testInitializeNewFailurePreservesOwnedFile();
	if (name == "booking_initialize_new_concurrent") return testConcurrentInitializeNew();
	if (name == "booking_open_modes_and_corruption") return testOpenModesAndCorruption();
	if (name == "booking_schema_compatibility") return testSchemaCompatibility();
	if (name == "booking_idempotency_and_conflict") return testIdempotencyAndConflict();
	if (name == "booking_overlap_adjacency_and_rooms") return testOverlapAdjacencyAndRooms();
	if (name == "booking_input_limits") return testBookingInputLimits();
#ifdef _WIN32
	if (name == "booking_two_processes") return testTwoProcesses(executable);
	if (name == "booking_crash_before_commit") return testCrash(executable, false);
	if (name == "booking_crash_after_commit") return testCrash(executable, true);
#endif
	if (name == "booking_busy_timeout") return testBusyTimeout();
	if (name == "booking_explicit_rollback") return testRollback();
	if (name == "booking_uncertain_receipt") return testUncertainReceipt();
	if (name == "sqlite_source_identity") return testSourceIdentity();
	throw std::runtime_error("unknown or unsupported test case: " + name);
}

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
	const std::wstring executable = fs::absolute(utf8ToWide(argv[0])).wstring();
	if (argc == 6 && std::string(argv[1]) == "--contend") {
		try {
			runContender(argv[2], argv[3], argv[4], argv[5]);
			return 0;
		} catch (const std::exception& error) {
			std::cerr << error.what() << '\n';
			return 2;
		}
	}
	if (argc == 5 && std::string(argv[1]) == "--crash") {
		try {
			testCrashChild(argv[2], argv[3], std::string(argv[4]) == "committed");
			return 0;
		} catch (const std::exception& error) {
			std::cerr << error.what() << '\n';
			return 2;
		}
	}
#else
	const std::wstring executable;
#endif
	if (argc != 3 || std::string(argv[1]) != "--case") {
		std::cerr << "Usage: rs24_booking_tests --case <name>\n";
		return 2;
	}
	try {
		runCase(argv[2], executable);
		std::cout << "PASS " << argv[2] << '\n';
		return 0;
	} catch (const std::exception& error) {
		std::cerr << "FAIL " << argv[2] << ": " << error.what() << '\n';
		return 1;
	}
}
