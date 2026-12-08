#include "p3_draft.hpp"
#include "SqliteBookingSchema.h"

#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef RS24_SQLITE_TESTING
#include "SqliteBookingRepositoryTestHooks.h"
#endif

namespace rivive::p3_draft {
namespace {
constexpr int kExpectedSqliteVersion = 3054001;
constexpr char kExpectedSqliteSourceId[] =
	"2026-10-16 14:45:20 555e07ef33f69a0957d24d8e555b702464a131d6f1607f4c3c1e4551e8e6ca76";
constexpr std::size_t kMaxBookingStringScalars = 128;

Error storageError(const char* message) {
	return {ErrorCode::StorageUnavailable, message};
}

bool isBusyCode(int code) {
	const int primary = code & 0xff;
	return primary == SQLITE_BUSY || primary == SQLITE_LOCKED;
}

Error sqliteError(sqlite3* database, const char* message) {
	return {isBusyCode(sqlite3_extended_errcode(database)) ? ErrorCode::Busy : ErrorCode::StorageUnavailable,
			message};
}

bool validUtf8(std::string_view value, std::size_t maximumScalars, bool requireNonempty) {
	if (requireNonempty && value.empty()) {
		return false;
	}

	std::size_t scalarCount = 0;
	for (std::size_t index = 0; index < value.size();) {
		const auto first = static_cast<unsigned char>(value[index]);
		std::uint32_t scalar = 0;
		std::size_t width = 0;
		if (first <= 0x7f) {
			scalar = first;
			width = 1;
		} else if (first >= 0xc2 && first <= 0xdf) {
			scalar = first & 0x1f;
			width = 2;
		} else if (first >= 0xe0 && first <= 0xef) {
			scalar = first & 0x0f;
			width = 3;
		} else if (first >= 0xf0 && first <= 0xf4) {
			scalar = first & 0x07;
			width = 4;
		} else {
			return false;
		}
		if (index + width > value.size()) {
			return false;
		}
		for (std::size_t offset = 1; offset < width; ++offset) {
			const auto next = static_cast<unsigned char>(value[index + offset]);
			if ((next & 0xc0) != 0x80) {
				return false;
			}
			scalar = (scalar << 6) | (next & 0x3f);
		}
		if ((width == 3 && scalar < 0x800) || (width == 4 && scalar < 0x10000) ||
			scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) {
			return false;
		}
		++scalarCount;
		if (scalarCount > maximumScalars) {
			return false;
		}
		index += width;
	}
	return true;
}

class Statement final {
public:
	Statement() = default;
	~Statement() {
		if (statement_ != nullptr) {
			sqlite3_finalize(statement_);
		}
	}
	Statement(const Statement&) = delete;
	Statement& operator=(const Statement&) = delete;

	bool prepare(sqlite3* database, const char* sql) {
		return sqlite3_prepare_v2(database, sql, -1, &statement_, nullptr) == SQLITE_OK;
	}
	bool reset() {
		if (statement_ == nullptr) {
			return true;
		}
		const int result = sqlite3_finalize(statement_);
		statement_ = nullptr;
		return result == SQLITE_OK;
	}
	sqlite3_stmt* get() const { return statement_; }

private:
	sqlite3_stmt* statement_ = nullptr;
};

class Transaction final {
public:
	explicit Transaction(sqlite3* database) : database_(database) {}
	~Transaction() {
		if (active_) {
			sqlite3_exec(database_, "ROLLBACK;", nullptr, nullptr, nullptr);
		}
	}
	Transaction(const Transaction&) = delete;
	Transaction& operator=(const Transaction&) = delete;

	bool begin() {
		if (sqlite3_exec(database_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) {
			return false;
		}
		active_ = true;
		return true;
	}
	bool rollback() {
		if (!active_) {
			return true;
		}
		const int result = sqlite3_exec(database_, "ROLLBACK;", nullptr, nullptr, nullptr);
		active_ = sqlite3_get_autocommit(database_) == 0;
		return result == SQLITE_OK && !active_;
	}
	void committed() { active_ = false; }

private:
	sqlite3* database_;
	bool active_ = false;
};

Error rollbackFailure(Transaction& transaction, Error original) {
	if (!transaction.rollback()) {
		return {ErrorCode::OutcomeUncertain, "booking transaction rollback outcome uncertain"};
	}
	return original;
}

bool bindText(sqlite3_stmt* statement, int index, const std::string& value) {
	if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
		return false;
	}
	return sqlite3_bind_text(statement, index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT) == SQLITE_OK;
}

std::optional<std::string> columnText(sqlite3_stmt* statement, int column) {
	if (sqlite3_column_type(statement, column) != SQLITE_TEXT) {
		return std::nullopt;
	}
	const auto* text = sqlite3_column_text(statement, column);
	const int bytes = sqlite3_column_bytes(statement, column);
	if (text == nullptr || bytes < 0) {
		return std::nullopt;
	}
	return std::string(reinterpret_cast<const char*>(text), static_cast<std::size_t>(bytes));
}

bool columnInteger(sqlite3_stmt* statement, int column, sqlite3_int64& value) {
	if (sqlite3_column_type(statement, column) != SQLITE_INTEGER) {
		return false;
	}
	value = sqlite3_column_int64(statement, column);
	return true;
}

struct SchemaObject {
	std::string type;
	std::string name;
	std::string table;
	std::string sql;

	bool operator==(const SchemaObject& other) const {
		return type == other.type && name == other.name && table == other.table && sql == other.sql;
	}
};

bool readSchema(sqlite3* database, std::vector<SchemaObject>& objects) {
	Statement statement;
	if (!statement.prepare(database,
			"SELECT type,name,tbl_name,sql FROM sqlite_schema "
			"WHERE name NOT LIKE 'sqlite_%' AND sql IS NOT NULL ORDER BY type,name;")) {
		return false;
	}
	int result = SQLITE_OK;
	while ((result = sqlite3_step(statement.get())) == SQLITE_ROW) {
		const auto type = columnText(statement.get(), 0);
		const auto name = columnText(statement.get(), 1);
		const auto table = columnText(statement.get(), 2);
		const auto sql = columnText(statement.get(), 3);
		if (!type || !name || !table || !sql) {
			return false;
		}
		objects.push_back({*type, *name, *table, *sql});
	}
	return result == SQLITE_DONE;
}

bool verifyForeignKeysEnabled(sqlite3* database) {
	Statement statement;
	if (!statement.prepare(database, "PRAGMA foreign_keys;")) {
		return false;
	}
	if (sqlite3_step(statement.get()) != SQLITE_ROW || sqlite3_column_type(statement.get(), 0) != SQLITE_INTEGER) {
		return false;
	}
	return sqlite3_column_int(statement.get(), 0) == 1;
}

bool verifyIntegrity(sqlite3* database) {
	Statement statement;
	if (!statement.prepare(database, "PRAGMA quick_check;")) {
		return false;
	}
	if (sqlite3_step(statement.get()) != SQLITE_ROW) {
		return false;
	}
	const auto result = columnText(statement.get(), 0);
	if (!result || *result != "ok" || sqlite3_step(statement.get()) != SQLITE_DONE) {
		return false;
	}

	Statement foreignKeys;
	if (!foreignKeys.prepare(database, "PRAGMA foreign_key_check;")) {
		return false;
	}
	return sqlite3_step(foreignKeys.get()) == SQLITE_DONE;
}

bool verifyExpectedSchema(sqlite3* database) {
	Statement version;
	if (!version.prepare(database, "PRAGMA user_version;") || sqlite3_step(version.get()) != SQLITE_ROW ||
		sqlite3_column_type(version.get(), 0) != SQLITE_INTEGER || sqlite3_column_int(version.get(), 0) != 1) {
		return false;
	}

	sqlite3* reference = nullptr;
	if (sqlite3_open_v2(":memory:", &reference,
			SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
		if (reference != nullptr) {
			sqlite3_close_v2(reference);
		}
		return false;
	}
	const bool foreignKeysSet = sqlite3_exec(reference, "PRAGMA foreign_keys=ON;", nullptr, nullptr, nullptr) == SQLITE_OK &&
								verifyForeignKeysEnabled(reference);
	const bool schemaCreated = foreignKeysSet &&
		sqlite3_exec(reference, detail::kBookingSchemaSql, nullptr, nullptr, nullptr) == SQLITE_OK &&
		sqlite3_exec(reference, "PRAGMA user_version=1;", nullptr, nullptr, nullptr) == SQLITE_OK;
	std::vector<SchemaObject> actual;
	std::vector<SchemaObject> expected;
	const bool actualRead = schemaCreated && readSchema(database, actual);
	const bool expectedRead = actualRead && readSchema(reference, expected);
	sqlite3_close_v2(reference);
	return expectedRead && actual == expected && verifyIntegrity(database);
}

class ExclusiveFileReservation final {
public:
	ExclusiveFileReservation() = default;
	~ExclusiveFileReservation() { close(); }
	ExclusiveFileReservation(const ExclusiveFileReservation&) = delete;
	ExclusiveFileReservation& operator=(const ExclusiveFileReservation&) = delete;

	bool create(const std::string& path) {
		if (path.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
			return false;
		}
#ifdef _WIN32
		const int wideLength = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(),
			static_cast<int>(path.size()), nullptr, 0);
		if (wideLength <= 0) {
			return false;
		}
		std::wstring widePath(static_cast<std::size_t>(wideLength), L'\0');
		if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), static_cast<int>(path.size()),
			widePath.data(), wideLength) != wideLength) {
			return false;
		}
		file_ = CreateFileW(widePath.c_str(), GENERIC_READ | GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_NEW,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		return file_ != INVALID_HANDLE_VALUE;
#else
	file_ = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR, S_IRUSR | S_IWUSR);
	return file_ >= 0;
#endif
	}

	bool close() {
#ifdef _WIN32
		if (file_ == INVALID_HANDLE_VALUE) {
			return true;
		}
		const HANDLE file = file_;
		file_ = INVALID_HANDLE_VALUE;
		return CloseHandle(file) != 0;
#else
		if (file_ < 0) {
			return true;
		}
		const int file = file_;
		file_ = -1;
		return ::close(file) == 0;
#endif
	}

private:
#ifdef _WIN32
	HANDLE file_ = INVALID_HANDLE_VALUE;
#else
	int file_ = -1;
#endif
};

bool setAndVerifyWritePragmas(sqlite3* database) {
	Statement journal;
	if (!journal.prepare(database, "PRAGMA journal_mode=WAL;") || sqlite3_step(journal.get()) != SQLITE_ROW) {
		return false;
	}
	const auto mode = columnText(journal.get(), 0);
	if (!mode || sqlite3_stricmp(mode->c_str(), "wal") != 0 || sqlite3_step(journal.get()) != SQLITE_DONE) {
		return false;
	}
	if (sqlite3_exec(database, "PRAGMA synchronous=FULL;", nullptr, nullptr, nullptr) != SQLITE_OK) {
		return false;
	}
	Statement synchronous;
	return synchronous.prepare(database, "PRAGMA synchronous;") &&
		   sqlite3_step(synchronous.get()) == SQLITE_ROW &&
		   sqlite3_column_type(synchronous.get(), 0) == SQLITE_INTEGER &&
		   sqlite3_column_int(synchronous.get(), 0) == 2 &&
		   sqlite3_step(synchronous.get()) == SQLITE_DONE;
}

} // namespace

SqliteBookingRepository::SqliteBookingRepository(SqliteConfiguration configuration)
	: configuration_(std::move(configuration)), database_(nullptr) {
	const auto fail = [this](const char* message) -> void {
		if (database_ != nullptr) {
			sqlite3_close_v2(database_);
			database_ = nullptr;
		}
		throw std::runtime_error(message);
	};

	if (sqlite3_libversion_number() != kExpectedSqliteVersion ||
		sqlite3_stricmp(sqlite3_sourceid(), kExpectedSqliteSourceId) != 0) {
		fail("SQLite runtime source identity mismatch");
	}
	if (configuration_.databasePath.empty() || configuration_.databasePath.find('\0') != std::string::npos ||
		configuration_.busyTimeout.count() < 0 ||
		configuration_.busyTimeout.count() > std::numeric_limits<int>::max()) {
		fail("invalid SQLite configuration");
	}

	if (configuration_.openMode != SqliteOpenMode::InitializeNew &&
		configuration_.openMode != SqliteOpenMode::OpenExisting) {
		fail("unsupported SQLite open mode");
	}
	std::array<ExclusiveFileReservation, 3> newFileReservations;
	if (configuration_.openMode == SqliteOpenMode::InitializeNew) {
		const std::array<std::string, 3> paths = {
			configuration_.databasePath,
			configuration_.databasePath + "-wal",
			configuration_.databasePath + "-shm"
		};
		for (std::size_t index = 0; index < paths.size(); ++index) {
			if (!newFileReservations[index].create(paths[index])) {
				fail("SQLite database or sidecar could not be created exclusively");
			}
		}
	}
	const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX;
	if (sqlite3_open_v2(configuration_.databasePath.c_str(), &database_, flags, nullptr) != SQLITE_OK) {
		fail("SQLite open failed");
	}
	if (sqlite3_extended_result_codes(database_, 1) != SQLITE_OK ||
		sqlite3_busy_timeout(database_, static_cast<int>(configuration_.busyTimeout.count())) != SQLITE_OK) {
		fail("SQLite connection configuration failed");
	}
	if (sqlite3_db_config(database_, SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION, 0, nullptr) != SQLITE_OK) {
		fail("SQLite extension loading could not be disabled");
	}
	if (sqlite3_exec(database_, "PRAGMA foreign_keys=ON;", nullptr, nullptr, nullptr) != SQLITE_OK ||
		!verifyForeignKeysEnabled(database_)) {
		fail("SQLite foreign key setup failed");
	}
#ifdef RS24_SQLITE_TESTING
	if (configuration_.openMode == SqliteOpenMode::InitializeNew &&
		sqlite_booking_test::consumeFailInitializeAfterOpen()) {
		fail("injected SQLite initialization failure");
	}
#endif

	if (configuration_.openMode == SqliteOpenMode::InitializeNew) {
		if (!setAndVerifyWritePragmas(database_)) {
			fail("SQLite WAL/FULL durability setup failed");
		}
		Transaction transaction(database_);
		if (!transaction.begin()) {
			fail("SQLite schema transaction could not begin");
		}
		if (sqlite3_exec(database_, detail::kBookingSchemaSql, nullptr, nullptr, nullptr) != SQLITE_OK ||
			sqlite3_exec(database_, "PRAGMA user_version=1;", nullptr, nullptr, nullptr) != SQLITE_OK) {
			if (!transaction.rollback()) {
				fail("SQLite schema initialization rollback outcome uncertain");
			}
			fail("SQLite schema initialization failed");
		}
		if (sqlite3_exec(database_, "COMMIT;", nullptr, nullptr, nullptr) != SQLITE_OK) {
			transaction.rollback();
			fail("SQLite schema initialization commit outcome uncertain");
		}
		transaction.committed();
	} else if (!verifyExpectedSchema(database_)) {
		fail("SQLite database schema or integrity is incompatible");
	}

	if (configuration_.openMode == SqliteOpenMode::OpenExisting && !setAndVerifyWritePragmas(database_)) {
		fail("SQLite WAL/FULL durability setup failed");
	}
	if (configuration_.openMode == SqliteOpenMode::InitializeNew) {
		for (auto reservation = newFileReservations.rbegin(); reservation != newFileReservations.rend(); ++reservation) {
			if (!reservation->close()) {
				fail("SQLite exclusive file reservation could not be released");
			}
		}
	}
}

SqliteBookingRepository::~SqliteBookingRepository() {
	std::lock_guard<std::mutex> lock(mutex_);
	if (database_ != nullptr) {
		sqlite3_close_v2(database_);
		database_ = nullptr;
	}
}

Result<std::vector<Room>> SqliteBookingRepository::listRooms() const {
	std::lock_guard<std::mutex> lock(mutex_);
	if (database_ == nullptr) {
		return storageError("database unavailable");
	}
	Statement statement;
	if (!statement.prepare(database_, "SELECT id,name FROM rooms ORDER BY id;")) {
		return sqliteError(database_, "rooms query failed");
	}
	std::vector<Room> rooms;
	int result = SQLITE_OK;
	while ((result = sqlite3_step(statement.get())) == SQLITE_ROW) {
		const auto id = columnText(statement.get(), 0);
		const auto name = columnText(statement.get(), 1);
		if (!id || !name || !validUtf8(*id, std::numeric_limits<std::size_t>::max(), true) ||
			!validUtf8(*name, std::numeric_limits<std::size_t>::max(), false)) {
			return storageError("room record contains invalid text");
		}
		rooms.push_back({*id, *name});
	}
	if (result != SQLITE_DONE) {
		return sqliteError(database_, "rooms read failed");
	}
	return rooms;
}

Result<BookingSnapshot> SqliteBookingRepository::snapshot() const {
	std::lock_guard<std::mutex> lock(mutex_);
	if (database_ == nullptr) {
		return storageError("database unavailable");
	}
	Statement statement;
	const char* query =
		"SELECT request_id,room_id,starts_at_ms,ends_at_ms,synthetic_label,created_at_ms,revision "
		"FROM bookings ORDER BY created_at_ms,request_id;";
	if (!statement.prepare(database_, query)) {
		return sqliteError(database_, "booking query failed");
	}
	BookingSnapshot result{0, {}};
	int step = SQLITE_OK;
	while ((step = sqlite3_step(statement.get())) == SQLITE_ROW) {
		const auto id = columnText(statement.get(), 0);
		const auto room = columnText(statement.get(), 1);
		const auto label = columnText(statement.get(), 4);
		sqlite3_int64 start = 0;
		sqlite3_int64 end = 0;
		sqlite3_int64 created = 0;
		sqlite3_int64 revision = 0;
		if (!id || !room || !label || !validUtf8(*id, kMaxBookingStringScalars, true) ||
			!validUtf8(*room, kMaxBookingStringScalars, true) ||
			!validUtf8(*label, kMaxBookingStringScalars, false) ||
			!columnInteger(statement.get(), 2, start) || !columnInteger(statement.get(), 3, end) || start >= end ||
			!columnInteger(statement.get(), 5, created) || !columnInteger(statement.get(), 6, revision) || revision <= 0) {
			return storageError("booking record is malformed");
		}
		const auto version = static_cast<Version>(revision);
		const auto utc = [](sqlite3_int64 milliseconds) {
			return UtcTime(std::chrono::milliseconds(milliseconds));
		};
		result.bookings.push_back({*id, *room, {utc(start), utc(end)}, *label, utc(created), version});
		result.revision = std::max(result.revision, version);
	}
	if (step != SQLITE_DONE) {
		return sqliteError(database_, "booking read failed");
	}
	return result;
}

Result<BookingCreateResult> SqliteBookingRepository::createIfAvailable(const BookingRequest& request, UtcTime now) {
	std::lock_guard<std::mutex> lock(mutex_);
	if (database_ == nullptr) {
		return storageError("database unavailable");
	}
	const auto start = request.interval.start.time_since_epoch().count();
	const auto end = request.interval.end.time_since_epoch().count();
	const auto createdAt = now.time_since_epoch().count();
	if (!validUtf8(request.id, kMaxBookingStringScalars, true) ||
		!validUtf8(request.roomId, kMaxBookingStringScalars, true) ||
		!validUtf8(request.syntheticLabel, kMaxBookingStringScalars, false) || start >= end) {
		return Error{ErrorCode::InvalidArgument, "invalid booking request"};
	}

	Transaction transaction(database_);
	if (!transaction.begin()) {
		return sqliteError(database_, "booking transaction could not begin");
	}
	const auto failTransaction = [&transaction](Error error) -> Result<BookingCreateResult> {
		return rollbackFailure(transaction, std::move(error));
	};

	Statement existing;
	if (!existing.prepare(database_,
			"SELECT room_id,starts_at_ms,ends_at_ms,synthetic_label,created_at_ms,revision "
			"FROM bookings WHERE request_id=?1;")) {
		return failTransaction(sqliteError(database_, "booking identity lookup failed"));
	}
	if (!bindText(existing.get(), 1, request.id)) {
		return failTransaction(storageError("booking identity could not be bound"));
	}
	int step = sqlite3_step(existing.get());
	if (step == SQLITE_ROW) {
		const auto room = columnText(existing.get(), 0);
		const auto label = columnText(existing.get(), 3);
		sqlite3_int64 priorStart = 0;
		sqlite3_int64 priorEnd = 0;
		sqlite3_int64 priorCreated = 0;
		sqlite3_int64 priorRevision = 0;
		if (!room || !label || !columnInteger(existing.get(), 1, priorStart) ||
			!columnInteger(existing.get(), 2, priorEnd) || !columnInteger(existing.get(), 4, priorCreated) ||
			!columnInteger(existing.get(), 5, priorRevision) || priorRevision <= 0) {
			return failTransaction(storageError("stored booking identity is malformed"));
		}
		const bool same = *room == request.roomId && priorStart == start && priorEnd == end &&
						  *label == request.syntheticLabel;
		if (!same) {
			return failTransaction({ErrorCode::Conflict, "request ID conflicts with existing booking"});
		}
		const auto utc = [](sqlite3_int64 milliseconds) {
			return UtcTime(std::chrono::milliseconds(milliseconds));
		};
		Booking booking{request.id, *room, {utc(priorStart), utc(priorEnd)}, *label, utc(priorCreated),
						static_cast<Version>(priorRevision)};
		if (sqlite3_step(existing.get()) != SQLITE_DONE || !existing.reset()) {
			return failTransaction(sqliteError(database_, "stored booking identity read failed"));
		}
		if (sqlite3_exec(database_, "COMMIT;", nullptr, nullptr, nullptr) != SQLITE_OK) {
			transaction.rollback();
			return Error{ErrorCode::OutcomeUncertain, "booking retry commit outcome uncertain"};
		}
		transaction.committed();
		return BookingCreateResult{std::move(booking), false};
	}
	if (step != SQLITE_DONE) {
		return failTransaction(sqliteError(database_, "booking identity lookup failed"));
	}

	Statement room;
	if (!room.prepare(database_, "SELECT 1 FROM rooms WHERE id=?1;")) {
		return failTransaction(sqliteError(database_, "room lookup failed"));
	}
	if (!bindText(room.get(), 1, request.roomId)) {
		return failTransaction(storageError("room identity could not be bound"));
	}
	step = sqlite3_step(room.get());
	if (step == SQLITE_DONE) {
		return failTransaction({ErrorCode::NotFound, "room not found"});
	}
	if (step != SQLITE_ROW) {
		return failTransaction(sqliteError(database_, "room lookup failed"));
	}
	if (sqlite3_step(room.get()) != SQLITE_DONE || !room.reset()) {
		return failTransaction(sqliteError(database_, "room lookup read failed"));
	}

	Statement overlap;
	if (!overlap.prepare(database_,
			"SELECT 1 FROM bookings WHERE room_id=?1 AND starts_at_ms < ?2 AND ends_at_ms > ?3 LIMIT 1;")) {
		return failTransaction(sqliteError(database_, "booking overlap check failed"));
	}
	if (!bindText(overlap.get(), 1, request.roomId) ||
		sqlite3_bind_int64(overlap.get(), 2, end) != SQLITE_OK ||
		sqlite3_bind_int64(overlap.get(), 3, start) != SQLITE_OK) {
		return failTransaction(storageError("booking overlap parameters could not be bound"));
	}
	step = sqlite3_step(overlap.get());
	if (step == SQLITE_ROW) {
		return failTransaction({ErrorCode::OverlapRejected, "room already booked for this interval"});
	}
	if (step != SQLITE_DONE || !overlap.reset()) {
		return failTransaction(sqliteError(database_, "booking overlap check failed"));
	}

	Statement revisionQuery;
	if (!revisionQuery.prepare(database_, "SELECT COALESCE(MAX(revision),0) FROM bookings;")) {
		return failTransaction(sqliteError(database_, "booking revision lookup failed"));
	}
	step = sqlite3_step(revisionQuery.get());
	sqlite3_int64 previousRevision = 0;
	if (step != SQLITE_ROW || !columnInteger(revisionQuery.get(), 0, previousRevision) || previousRevision < 0) {
		return failTransaction(storageError("booking revision is malformed"));
	}
	if (previousRevision == std::numeric_limits<sqlite3_int64>::max()) {
		return failTransaction({ErrorCode::LimitExceeded, "booking revision exhausted"});
	}
	if (sqlite3_step(revisionQuery.get()) != SQLITE_DONE || !revisionQuery.reset()) {
		return failTransaction(sqliteError(database_, "booking revision read failed"));
	}
	const auto revision = previousRevision + 1;

	Statement insert;
	if (!insert.prepare(database_,
			"INSERT INTO bookings(request_id,room_id,starts_at_ms,ends_at_ms,synthetic_label,created_at_ms,revision) "
			"VALUES(?1,?2,?3,?4,?5,?6,?7);")) {
		return failTransaction(sqliteError(database_, "booking insert could not be prepared"));
	}
	if (!bindText(insert.get(), 1, request.id) || !bindText(insert.get(), 2, request.roomId) ||
		sqlite3_bind_int64(insert.get(), 3, start) != SQLITE_OK ||
		sqlite3_bind_int64(insert.get(), 4, end) != SQLITE_OK ||
		!bindText(insert.get(), 5, request.syntheticLabel) ||
		sqlite3_bind_int64(insert.get(), 6, createdAt) != SQLITE_OK ||
		sqlite3_bind_int64(insert.get(), 7, revision) != SQLITE_OK) {
		return failTransaction(storageError("booking insert parameters could not be bound"));
	}
	step = sqlite3_step(insert.get());
	if (step != SQLITE_DONE) {
		const int extended = sqlite3_extended_errcode(database_);
		if ((extended & 0xff) == SQLITE_CONSTRAINT) {
			if (!transaction.rollback()) {
				return Error{ErrorCode::OutcomeUncertain, "booking constraint rollback outcome uncertain"};
			}
			if (extended == SQLITE_CONSTRAINT_TRIGGER) {
				return Error{ErrorCode::OverlapRejected, "room already booked for this interval"};
			}
			return Error{ErrorCode::Conflict, "booking constraint rejected"};
		}
		return failTransaction(sqliteError(database_, "booking insert failed"));
	}

#ifdef RS24_SQLITE_TESTING
	if (sqlite_booking_test::consumeFailAfterInsert()) {
		return failTransaction(storageError("injected pre-commit failure"));
	}
#endif

	if (sqlite3_exec(database_, "COMMIT;", nullptr, nullptr, nullptr) != SQLITE_OK) {
		transaction.rollback();
		return Error{ErrorCode::OutcomeUncertain, "booking commit outcome uncertain"};
	}
	transaction.committed();
#ifdef RS24_SQLITE_TESTING
	if (sqlite_booking_test::consumeUncertainAfterCommit()) {
		return Error{ErrorCode::OutcomeUncertain, "injected uncertain booking receipt"};
	}
#endif
	const auto utc = [](sqlite3_int64 milliseconds) {
		return UtcTime(std::chrono::milliseconds(milliseconds));
	};
	return BookingCreateResult{{request.id, request.roomId, request.interval, request.syntheticLabel,
								utc(createdAt), static_cast<Version>(revision)}, true};
}

} // namespace rivive::p3_draft
