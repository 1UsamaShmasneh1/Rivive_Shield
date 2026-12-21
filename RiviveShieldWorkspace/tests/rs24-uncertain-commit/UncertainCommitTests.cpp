#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <sqlite3.h>
#include "p3_draft.hpp"
#include "IncidentJsonCodecInternal.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace rivive::p3_draft;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
namespace codec = rivive::rs24::incident_codec_detail;
using Int = sqlite3_int64;
using State = IncidentStatus;

const char* stage = "startup";
std::string runId;

struct Failure {
    std::string reason, expected, actual;
};

void require(bool ok, const char* why) {
    if (!ok) throw Failure{why, "true", "false"};
}

template<class A, class B>
void number(A actual, B expected, const char* why) {
    if (actual != expected) throw Failure{why, std::to_string(expected), std::to_string(actual)};
}

void sqlOk(int rc, const char* operation) {
    number(rc, SQLITE_OK, operation);
}

template<class T>
T take(Result<T> result, const char* what) {
    if (const auto* e = std::get_if<Error>(&result))
        throw Failure{what, "success", "ErrorCode_" + std::to_string(static_cast<int>(e->code))};
    return std::get<T>(std::move(result));
}

template<class T>
bool uncertain(const Result<T>& result, const char* what) {
    const auto* e = std::get_if<Error>(&result);
    if (!e || e->code != ErrorCode::OutcomeUncertain)
        throw Failure{what, "OutcomeUncertain", e ? "ErrorCode_" + std::to_string(static_cast<int>(e->code)) : "value"};
    return e->code == ErrorCode::OutcomeUncertain;
}

Int ms(UtcTime t) { return t.time_since_epoch().count(); }
UtcTime wall() { return std::chrono::time_point_cast<std::chrono::milliseconds>(UtcTime::clock::now()); }

template<std::size_t N>
std::string hexBytes(const BYTE (&bytes)[N]) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (BYTE b : bytes) {
        text += digits[b >> 4];
        text += digits[b & 15];
    }
    return text;
}

std::string newId() {
    BYTE bytes[16]{};
    require(BCryptGenRandom(nullptr, bytes, sizeof bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0, "random_id");
    return hexBytes(bytes);
}

std::string eventDigest(std::string json) {
    BYTE digest[32]{};
    require(json.size() <= codec::kMaxRecordBytes, "record_size");
    require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(json.data()),
                       static_cast<ULONG>(json.size()), digest, sizeof digest) == 0, "event_hash");
    return "record-sha256:" + hexBytes(digest);
}

// Only two reserved file names and their SQLite sidecars can be removed.
class Sandbox {
    const fs::path parent = fs::canonical(fs::temp_directory_path());
    const fs::path root = parent / ("rs24-w13-" + runId);
    std::vector<fs::path> owned;
    bool active = false;

    void verifyRoot() const {
        const auto attributes = GetFileAttributesW(root.c_str());
        require(active && attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                root.parent_path() == parent && fs::canonical(root) == root, "private_directory");
    }
public:
    Sandbox() {
        require(fs::create_directory(root), "fresh_directory");
        active = true;
    }
    Sandbox(const Sandbox&) = delete;
    Sandbox& operator=(const Sandbox&) = delete;

    fs::path reserve(bool fault) {
        verifyRoot();
        const auto file = root / (fault ? "injected.db" : "control.db");
        for (const auto suffix : {L"", L"-wal", L"-shm", L"-journal"})
            require(!fs::exists(fs::path(file.wstring() + suffix)), "fresh_file");
        owned.push_back(file);
        return file;
    }

    bool clean() {
        verifyRoot();
        std::size_t databasesRemoved = 0;
        for (const auto& file : owned) {
            for (const auto suffix : {L"-wal", L"-shm", L"-journal", L""}) {
                const fs::path path(file.wstring() + suffix);
                if (!fs::exists(path)) continue;
                const auto attributes = GetFileAttributesW(path.c_str());
                require(attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                        path.parent_path() == root && fs::is_regular_file(path) &&
                        fs::canonical(path).parent_path() == root, "owned_file");
                require(fs::remove(path) && !fs::exists(path), "remove_file");
                if (path == file) ++databasesRemoved;
            }
        }
        require(fs::is_empty(root) && fs::remove(root), "remove_directory");
        active = fs::exists(root);
        return !active && databasesRemoved == 2;
    }
    ~Sandbox() {
        if (active) {
            try { clean(); } catch (...) { std::cerr << "cleanup incomplete run=" << runId << '\n'; }
        }
    }
};

SqliteConfiguration config(const fs::path& path, SqliteOpenMode mode = SqliteOpenMode::OpenExisting) {
    return {path.u8string(), 0ms, mode};
}

using Cell = std::variant<std::monostate, Int, std::string>;
using Row = std::vector<Cell>;
using Rows = std::vector<Row>;
constexpr std::monostate nullCell{};

// Preserve storage classes. An integer with the right spelling stored as TEXT must fail.
Rows query(sqlite3* db, const char* sql, const std::string* json = nullptr) {
    sqlite3_stmt* raw = nullptr;
    const int rc = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
    sqlOk(rc, "prepare_query");
    require(raw != nullptr, "nonempty_statement");
    if (json) sqlOk(sqlite3_bind_text(raw, 1, json->c_str(), -1, SQLITE_TRANSIENT), "bind_expected_json");
    Rows rows;
    int step = sqlite3_step(raw);
    while (step == SQLITE_ROW) {
        auto& row = rows.emplace_back();
        for (int i = 0; i < sqlite3_column_count(raw); ++i) {
            const int type = sqlite3_column_type(raw, i);
            if (type == SQLITE_INTEGER) row.emplace_back(sqlite3_column_int64(raw, i));
            else if (type == SQLITE_NULL) row.emplace_back(nullCell);
            else if (type == SQLITE_TEXT) {
                const auto* text = sqlite3_column_text(raw, i);
                require(text != nullptr, "text_value");
                row.emplace_back(std::string(reinterpret_cast<const char*>(text),
                                             static_cast<std::size_t>(sqlite3_column_bytes(raw, i))));
            } else throw Failure{"column_type", "integer_text_or_null", std::to_string(type)};
        }
        step = sqlite3_step(raw);
    }
    number(step, SQLITE_DONE, "query_end");
    sqlOk(sqlite3_finalize(stmt.release()), "query_finalize");
    return rows;
}

void match(const Rows& actual, const Rows& expected, const char* what) {
    number(actual.size(), expected.size(), what);
    for (std::size_t i = 0; i < actual.size(); ++i) {
        number(actual[i].size(), expected[i].size(), what);
        for (std::size_t j = 0; j < actual[i].size(); ++j) {
            if (actual[i][j] != expected[i][j]) {
                const auto field = std::string(what) + "_row" + std::to_string(i) + "_col" + std::to_string(j);
                const auto& a = actual[i][j];
                const auto& e = expected[i][j];
                number(a.index(), e.index(), field.c_str());
                if (const auto* n = std::get_if<Int>(&a)) number(*n, std::get<Int>(e), field.c_str());
                throw Failure{field, "matching_text", "different_text"};
            }
        }
    }
}

void idle(sqlite3* db) {
    number(sqlite3_get_autocommit(db), 1, "autocommit");
    number(sqlite3_txn_state(db, nullptr), SQLITE_TXN_NONE, "transaction_state");
    require(!sqlite3_next_stmt(db, nullptr), "no_outstanding_statements");
}

template<class F>
void connection(const fs::path& path, int flags, F inspect) {
    sqlite3* raw = nullptr;
    const int rc = sqlite3_open_v2(path.u8string().c_str(), &raw, flags, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db(raw, sqlite3_close_v2);
    sqlOk(rc, "open_connection");
    number(sqlite3_db_readonly(raw, "main"), flags == SQLITE_OPEN_READONLY ? 1 : 0, "connection_access");
    sqlOk(sqlite3_exec(raw, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr), "enable_foreign_keys");
    match(query(raw, "PRAGMA foreign_keys"), {{Int{1}}}, "foreign_keys");
    inspect(raw);
    idle(raw);
    sqlOk(sqlite3_close(raw), "close_connection");
    static_cast<void>(db.release());
}

Rows schema(sqlite3* db) {
    auto rows = query(db, "SELECT type,name,tbl_name,rootpage,sql FROM sqlite_schema ORDER BY type,name");
    require(!rows.empty(), "schema_present");
    rows.push_back(query(db, "PRAGMA application_id").at(0));
    rows.push_back(query(db, "PRAGMA user_version").at(0));
    match(query(db, "PRAGMA journal_mode"), {{"wal"}}, "journal_mode");
    return rows;
}

template<class F>
bool readOnly(const fs::path& path, const Rows& before, F inspect) {
    bool sound = false;
    connection(path, SQLITE_OPEN_READONLY, [&](sqlite3* db) {
        match(schema(db), before, "schema_and_identity");
        inspect(db);
        const auto quick = query(db, "PRAGMA quick_check");
        const auto full = query(db, "PRAGMA integrity_check");
        const auto keys = query(db, "PRAGMA foreign_key_check");
        match(quick, {{"ok"}}, "quick_check");
        match(full, {{"ok"}}, "integrity_check");
        match(keys, {}, "foreign_key_check");
        sound = quick == full && keys.empty();
    });
    std::cout << "run=" << runId << " phase=" << stage
              << " readonly=1 schema_equal=1 identity_equal=1 quick_check=ok integrity_check=ok foreign_key_rows=0 closed=1\n";
    return sound;
}

// The executable is single-threaded. Registration lasts only through OpenExisting.
class Capture {
    inline static Capture* active = nullptr;
    fs::path target;
    sqlite3* borrowed = nullptr;
    int matches = 0;
    bool failed = false;
    static int inspect(sqlite3* db, char**, const sqlite3_api_routines*) noexcept {
        auto* self = active;
        if (!self) return SQLITE_OK;
        try {
            const char* name = sqlite3_db_filename(db, "main");
            if (name && *name && std::strcmp(name, ":memory:") != 0 && sqlite3_db_readonly(db, "main") == 0 &&
                _wcsicmp(fs::u8path(name).lexically_normal().c_str(), self->target.c_str()) == 0) {
                ++self->matches;
                self->borrowed = db;
            }
        } catch (...) { self->failed = true; }
        return SQLITE_OK;
    }
    static auto entry() { return reinterpret_cast<void(*)()>(inspect); }
public:
    explicit Capture(const fs::path& path) : target(path.lexically_normal()) {
        require(!active, "exclusive_capture");
        sqlOk(sqlite3_auto_extension(entry()), "register_capture");
        active = this;
    }
    ~Capture() {
        if (active == this) {
            sqlite3_cancel_auto_extension(entry());
            active = nullptr;
        }
    }
    sqlite3* finish() {
        const int removed = sqlite3_cancel_auto_extension(entry());
        active = nullptr;
        number(removed, 1, "cancel_capture");
        number(matches, 1, "matching_writers");
        require(!failed && borrowed && sqlite3_db_readonly(borrowed, "main") == 0, "writer_capture");
        idle(borrowed);
        match(query(borrowed, "PRAGMA journal_mode"), {{"wal"}}, "writer_wal");
        std::cout << "run=" << runId << " phase=" << stage << " matching_writers=" << matches
                  << " schema=main readwrite=1 journal=wal extension_removed=" << removed << '\n';
        return borrowed;
    }
};

struct CloseWitness {
    sqlite3* expected = nullptr;
    int count = 0;
    static int trace(unsigned mask, void* context, void* handle, void*) noexcept {
        auto& witness = *static_cast<CloseWitness*>(context);
        if (mask == SQLITE_TRACE_CLOSE && handle == witness.expected) ++witness.count;
        return 0;
    }
};

template<class Store, class F>
void onWriter(const fs::path& path, F exercise) {
    CloseWitness close;
    {
        Capture capture(path);
        Store store(config(path));
        sqlite3* db = capture.finish();
        exercise(store, db);
        idle(db);
        close.expected = db;
        sqlOk(sqlite3_trace_v2(db, SQLITE_TRACE_CLOSE, CloseWitness::trace, &close), "observe_writer_close");
    }
    number(close.count, 1, "writer_close");
}

struct Change {
    int op{};
    char table[48]{};
    Int rowid{};
};

// Trace counts attempts, including a BEGIN that fails before any update.
// Trigger comments are not statements. Only the update hook counts rows.
class Probe {
    sqlite3* db;
    const Int priorChanges;
    Int windowChanges = -1;
    int atReturn = -1;
    int txnAtReturn = -1;
    bool tracing = false;
    bool armed = false;
    bool badOrder = false;
    bool fault;
    int statements = 0;
    int dml = 0;
    int commits = 0;
    int rollbacks = 0;
    int pages = 0;
    std::array<Change, 8> changes{};

    static int statement(unsigned, void* ctx, void*, void* detail) noexcept {
        auto& p = *static_cast<Probe*>(ctx);
        if (!detail) { p.badOrder = true; return 0; }
        std::string_view sql(static_cast<const char*>(detail));
        const auto first = sql.find_first_not_of(" \n\t\r");
        if (first == sql.npos) return 0;
        sql.remove_prefix(first);
        if (sql.substr(0, 2) == "--") return 0;
        if (sql.back() == ';') sql.remove_suffix(1);
        ++p.statements;
        if (sql.substr(0, 5) == "BEGIN") {
            ++p.begins;
            if (sql != "BEGIN IMMEDIATE" || p.statements != 1) p.badOrder = true;
        } else if (sql == "COMMIT") {
            ++p.commits;
            if (p.begins != 1 || !p.writes || p.walCalls) p.badOrder = true;
        } else if (sql == "ROLLBACK") {
            ++p.rollbacks;
            if (p.walCalls != 1) p.badOrder = true;
        } else if (sql.substr(0, 6) != "SELECT") {
            ++p.dml;
            if (p.begins != 1 || p.commits) p.badOrder = true;
        }
        return 0;
    }

    static void update(void* ctx, int op, const char* schemaName, const char* table, Int id) noexcept {
        auto& p = *static_cast<Probe*>(ctx);
        const auto index = p.writes++;
        if (index >= p.changes.size() || !schemaName || std::strcmp(schemaName, "main") != 0 ||
            !table || std::strlen(table) >= sizeof p.changes[0].table || p.begins != 1 || p.commits || p.walCalls) {
            p.badOrder = true;
            return;
        }
        auto& change = p.changes[index];
        change.op = op;
        change.rowid = id;
        std::memcpy(change.table, table, std::strlen(table) + 1);
    }

    static int afterCommit(void* ctx, sqlite3* handle, const char* name, int count) noexcept {
        auto& p = *static_cast<Probe*>(ctx);
        ++p.walCalls;
        if (p.walCalls != 1 || handle != p.db || !name || std::strcmp(name, "main") != 0 ||
            count <= 0 || p.commits != 1 || p.begins != 1 || p.badOrder) {
            p.badOrder = true;
            return SQLITE_OK;
        }
        p.pages = count;
        p.code = p.fault ? SQLITE_IOERR : SQLITE_OK;
        return p.code;
    }

    int detach() noexcept {
        if (armed) disarm();
        if (!tracing) return SQLITE_OK;
        sqlite3_update_hook(db, nullptr, nullptr);
        tracing = false;
        return sqlite3_trace_v2(db, 0, nullptr, nullptr);
    }
public:
    int begins = 0;
    int walCalls = 0;
    int code = -1;
    std::size_t writes = 0;

    Probe(sqlite3* writer, bool inject)
        : db(writer), priorChanges(sqlite3_total_changes64(db)), fault(inject) {
        idle(db);
        sqlOk(sqlite3_trace_v2(db, SQLITE_TRACE_STMT, statement, this), "trace_writer");
        tracing = true;
        sqlite3_update_hook(db, update, this);
    }
    Probe(const Probe&) = delete;
    Probe& operator=(const Probe&) = delete;
    ~Probe() { detach(); }

    void arm() {
        require(tracing && !armed && !walCalls, "single_wal_window");
        sqlite3_wal_hook(db, afterCommit, this);
        armed = true;
    }
    void disarm() noexcept {
        if (sqlite3_wal_hook(db, nullptr, nullptr) != this) badOrder = true;
        armed = false;
        atReturn = sqlite3_get_autocommit(db);
        txnAtReturn = sqlite3_txn_state(db, nullptr);
    }

    void check(bool booking) const {
        const auto delta = tracing ? sqlite3_total_changes64(db) - priorChanges : windowChanges;
        std::cout << "run=" << runId << " phase=" << stage << " BEGIN_IMMEDIATE=" << begins
                  << " dml=" << dml << " row_changes=" << writes << " total_delta=" << delta;
        for (std::size_t i = 0; i < std::min(writes, changes.size()); ++i) {
            const auto& c = changes[i];
            std::cout << ' ' << (c.op == SQLITE_INSERT ? "INSERT" : c.op == SQLITE_UPDATE ? "UPDATE" : "OTHER")
                      << ":main." << c.table << ":rowid=" << c.rowid;
        }
        std::cout << " COMMIT=" << commits << " wal_calls=" << walCalls << " pages=" << pages
                  << " returned=" << code << " rollback_statements=" << rollbacks
                  << " autocommit=" << atReturn << '\n';
        number(atReturn, 1, "autocommit_at_return");
        number(txnAtReturn, SQLITE_TXN_NONE, "idle_at_return");
        number(begins, 1, "transaction_attempts");
        number(writes, booking ? std::size_t{1} : std::size_t{5}, "row_changes");
        number(dml, static_cast<int>(writes), "write_statements");
        number(delta, static_cast<Int>(writes), "total_row_changes");
        number(commits, 1, "commit_count");
        number(walCalls, 1, "wal_calls");
        number(code, fault ? SQLITE_IOERR : SQLITE_OK, "wal_return");
        require(!badOrder && pages > 0 && !armed && rollbacks <= (fault ? 1 : 0), "commit_order");
        constexpr const char* incidentTables[]{"approvals", "attempts", "incidents", "accepted_events", "record_history"};
        for (std::size_t i = 0; i < writes; ++i) {
            const auto& c = changes[i];
            number(c.op, !booking && i == 2 ? SQLITE_UPDATE : SQLITE_INSERT, "mutation_type");
            require(std::strcmp(c.table, booking ? "bookings" : incidentTables[i]) == 0, "mutation_order");
        }
        idle(db);
    }
    int traced() const { return statements; }
    void finish() {
        if (tracing) windowChanges = sqlite3_total_changes64(db) - priorChanges;
        sqlOk(detach(), "detach_trace");
    }
};

struct Outcome {
    int wal{}, injected{}, retry{};
    bool error{}, success{}, integrity{}, blocked{};
    std::size_t writes{}, rows{}, prepared{}, claims{}, executions{};
    Version version{};
    void measure(const Probe& p) {
        wal = p.walCalls;
        injected = p.code;
        writes = p.writes;
        retry = p.begins - 1;
    }
};

Row bookingRow(const Booking& booking) {
    return {booking.id, booking.roomId, ms(booking.interval.start), ms(booking.interval.end),
            booking.syntheticLabel, ms(booking.createdAt), static_cast<Int>(booking.version)};
}

void bookingTrial(const fs::path& path, bool fault, Outcome& out) {
    stage = fault ? "booking_inject" : "booking_control";
    const BookingRequest first{"b1", "room-a", {UtcTime{1001ms}, UtcTime{2002ms}}, "prior"};
    const BookingRequest second{"b2", "room-a", {UtcTime{3003ms}, UtcTime{4004ms}}, "candidate"};
    const UtcTime firstTime{501ms}, secondTime{2502ms};
    const Row old{first.id, first.roomId, ms(first.interval.start), ms(first.interval.end),
                  first.syntheticLabel, ms(firstTime), Int{1}};
    const Row next{second.id, second.roomId, ms(second.interval.start), ms(second.interval.end),
                   second.syntheticLabel, ms(secondTime), Int{2}};
    const Rows rooms{{"room-a", "Room A"}};
    constexpr auto selectBookings = "SELECT request_id,room_id,starts_at_ms,ends_at_ms,synthetic_label,"
                                    "created_at_ms,revision FROM bookings ORDER BY revision";
    { SqliteBookingRepository init(config(path, SqliteOpenMode::InitializeNew)); }
    connection(path, SQLITE_OPEN_READWRITE, [](sqlite3* db) {
        sqlOk(sqlite3_exec(db, "INSERT INTO rooms(id,name) VALUES('room-a','Room A')", nullptr, nullptr, nullptr),
              "seed_room");
    });

    Rows before;
    Row preserved;
    onWriter<SqliteBookingRepository>(path, [&](auto& store, sqlite3* db) {
        const auto seed = take(store.createIfAvailable(first, firstTime), "first_create");
        require(seed.created, "first_created");
        match({bookingRow(seed.booking)}, {old}, "first_response");
        const auto prior = take(store.snapshot(), "initial_snapshot");
        require(prior.revision == 1 && prior.bookings.size() == 1, "initial_revision");
        preserved = bookingRow(prior.bookings.front());
        match({preserved}, {old}, "first_snapshot");
        match(query(db, selectBookings), {preserved}, "booking_seed");
        match(query(db, "SELECT id,name FROM rooms"), rooms, "room_seed");
        before = schema(db);
        std::cout << "run=" << runId << " phase=" << stage << " seed_request=" << first.id
                  << " created=" << seed.created << " prior_revision=" << prior.revision
                  << " prior_created_ms=" << ms(seed.booking.createdAt) << '\n';

        Probe probe(db, fault);
        probe.arm();
        const auto answer = store.createIfAvailable(second, secondTime);
        probe.disarm();
        probe.finish();
        probe.check(true);
        const bool value = std::holds_alternative<BookingCreateResult>(answer);
        if (fault) {
            out.measure(probe);
            out.success = value;
            out.error = uncertain(answer, "second_create");
            require(!out.success, "absent_booking_result");
        } else {
            const auto result = take(answer, "control_create");
            require(result.created, "created_second");
            match({bookingRow(result.booking)}, {next}, "control_response");
        }
        std::cout << "run=" << runId << " phase=" << stage << " request=" << second.id
                  << " create_result=" << value << " outcome=" << (value ? "created" : "OutcomeUncertain")
                  << " retry=" << probe.begins - 1 << '\n';
    });

    stage = fault ? "booking_inject_reopen" : "booking_control_reopen";
    std::size_t count = 0;
    const bool integrity = readOnly(path, before, [&](sqlite3* db) {
        match(query(db, "SELECT id,name FROM rooms"), rooms, "room_readback");
        const auto rows = query(db, selectBookings);
        match(rows, {preserved, next}, "booking_readback");
        count = rows.size();
    });
    {
        SqliteBookingRepository reader(config(path));
        const auto list = take(reader.listRooms(), "reopen_rooms");
        require(list.size() == 1, "one_room");
        match({{list[0].id, list[0].name}}, rooms, "room_api");
        const auto snapshot = take(reader.snapshot(), "reopen_bookings");
        require(snapshot.revision == 2 && snapshot.bookings.size() == count, "reopen_revision");
        match({bookingRow(snapshot.bookings.at(0)), bookingRow(snapshot.bookings.at(1))},
              {preserved, next}, "booking_api");
        std::cout << "run=" << runId << " phase=" << stage << " OpenExisting=1 prior_unchanged=1"
                  << " typed_rows=" << count << " revision=" << snapshot.revision
                  << " second_created_ms=" << ms(snapshot.bookings.at(1).createdAt) << '\n';
        if (fault) {
            out.version = snapshot.revision;
            out.rows = count;
        }
    }
    out.integrity = fault ? out.integrity && integrity : integrity;
}

// The sequence distinguishes the executor's first load from the owner's
// post-claim read. Each virtual call is counted before delegation, even on error.
struct Calls {
    std::string order;
    std::size_t loads{}, claims{}, observations{}, terminations{};
};

struct ScriptProcess final : OwnedDemoProcess {
    Calls& calls;
    ProcessObservation running;
    ScriptProcess(Calls& counts, UtcTime at)
        : calls(counts), running{{"fixture", 2, 4, "after"}, ProcessState::Running, at, {}, false} {}
    Result<ProcessObservation> observe() override {
        ++calls.observations;
        calls.order += 'O';
        return running;
    }
    Result<ProcessIdentity> start(Deadline) override { throw Failure{"start", "forbidden", "called"}; }
    Status forceStop(const ProcessIdentity&, Deadline) override { throw Failure{"forceStop", "forbidden", "called"}; }
    Status requestGracefulStop(const ProcessIdentity&, Deadline) override {
        throw Failure{"requestGracefulStop", "forbidden", "called"};
    }
};

struct SaveCall {
    Version expected;
    IncidentRecord candidate;
    UtcTime earliest, latest;
    Result<SaveReceipt> result;
};

struct WatchedStore final : SqliteIncidentRepository {
    using SqliteIncidentRepository::SqliteIncidentRepository;
    mutable Calls calls;
    std::vector<SaveCall> saves;
    std::optional<Result<DispatchReceipt>> dispatch;
    std::optional<Result<SaveReceipt>> retirement;
    Probe* preparation = nullptr;
    bool inject = false;

    Result<SaveReceipt> save(const IncidentRecord& record, Version expected) override {
        calls.order += 'S';
        auto candidate = record;
        const bool target = preparation && expected == 4 && record.recordVersion == 5;
        const auto earliest = wall();
        if (target) preparation->arm();
        auto result = SqliteIncidentRepository::save(record, expected);
        if (target) {
            preparation->disarm();
            // Keep tracing through the blocked second drain only in the fault trial.
            if (!inject) preparation->finish();
            preparation = nullptr;
        }
        saves.push_back({expected, std::move(candidate), earliest, wall(), result});
        return result;
    }
    Result<IncidentRecord> load(const IncidentId& id) const override {
        ++calls.loads;
        calls.order += 'L';
        return SqliteIncidentRepository::load(id);
    }
    Result<std::vector<IncidentRecord>> loadPending() const override {
        calls.order += 'P';
        return SqliteIncidentRepository::loadPending();
    }
    Result<DispatchReceipt> claimDispatch(const IncidentId& id, const AttemptId& aid,
                                          Version expected, UtcTime when) override {
        ++calls.claims;
        calls.order += 'C';
        auto result = SqliteIncidentRepository::claimDispatch(id, aid, expected, when);
        dispatch = result;
        return result;
    }
    Result<SaveReceipt> terminatePreparedAttempt(const IncidentId& id, const AttemptId& aid,
                                                 Version expected, UtcTime when,
                                                 const std::string& reason) override {
        ++calls.terminations;
        calls.order += 'T';
        auto result = SqliteIncidentRepository::terminatePreparedAttempt(id, aid, expected, when, reason);
        retirement = result;
        return result;
    }
};

struct Controller {
    Now now;
    ScriptProcess process;
    PlanPolicy policy;
    DiagnosticAgent agent;
    DatabaseVerifier verifierDb;
    RecoveryVerifier verifier;
    IncidentStateMachine machine;
    RepairExecutor executor;
    IncidentOrchestrator core;

    Controller(WatchedStore& store, UtcTime at)
        : now([at] { return at; }), process(store.calls, at), policy({}), agent(policy, now),
          verifier(process, verifierDb, {}, now), executor(process, store, policy, now),
          core(store, agent, executor, verifier, machine, now, 8) {}

    Result<std::size_t> drain() {
        const auto deadline = SteadyTime::clock::now() + 5s;
        auto result = core.processPending(1, deadline);
        require(SteadyTime::clock::now() < deadline, "drain_deadline");
        return result;
    }
};

struct Scenario {
    const UtcTime start = wall() - 1s;
    const UtcTime at = start + 10ms;
    const ProcessIdentity old{"fixture", 1, 3, "before"};
    const Evidence exited{"exit", start, EvidenceKind::Process,
                          ProcessObservation{old, ProcessState::Exited, start, 1u, false}};
    const Evidence audit{"audit", start + 1ms, EvidenceKind::Database,
                         DatabaseCheck{CheckOutcome::Passed, CheckOutcome::Passed, true, start + 1ms,
                                       "ok", old, "test-db"}};
    const RepairPlan plan{"start", "incident", 1, ActionId::StartStoppedOwnedTarget, old,
                          {"exit", "audit"}, start + 2ms, start + 2min, "scripted start"};
    const RuleAudit rule{"fixture", "RS25-R1", plan.evidenceRefs, start + 2ms};
    const Approval approval{"a", plan.id, plan.revision, plan.incidentId, 4,
                            ApprovalDecision::Approve, start + 3ms, "test"};
    void valid() const {
        const auto now = wall();
        require(at <= now && now + 5s < plan.expiresAt, "valid_plan_and_clock");
    }
};

void sameRecord(const IncidentRecord& actual, const IncidentRecord& expected, const char* why) {
    number(actual.recordVersion, expected.recordVersion, why);
    number(actual.incident.revision, expected.incident.revision, why);
    number(static_cast<int>(actual.incident.status), static_cast<int>(expected.incident.status), why);
    require(codec::Encode(actual) == codec::Encode(expected), why);
}

struct Snapshot {
    IncidentRecord record;
    Int earliest, latest;
};
using Ledger = std::vector<Snapshot>;

void appendReceipt(Ledger& ledger, const IncidentRecord& expected, const SaveReceipt& receipt) {
    require(receipt.incidentId == expected.incident.id, "receipt_incident");
    number(receipt.recordVersion, expected.recordVersion, "receipt_version");
    ledger.push_back({expected, ms(receipt.committedAt), ms(receipt.committedAt)});
}

void saved(Ledger& ledger, const IncidentRecord& expected, const SaveCall& call) {
    number(call.expected, expected.recordVersion - 1, "save_expected_version");
    sameRecord(call.candidate, expected, "save_candidate");
    const auto receipt = take(call.result, "save_receipt");
    require(receipt.committedAt >= call.earliest && receipt.committedAt <= call.latest, "receipt_time");
    appendReceipt(ledger, expected, receipt);
}

void checkView(Controller& controller, const IncidentRecord& record, bool blocked) {
    const auto view = take(controller.core.view(), "durable_view");
    require(view.durable && !view.visibleError && view.current && view.repairsBlocked == blocked, "published_view");
    sameRecord(*view.current, record, "published_record");
}

void checkApi(SqliteIncidentRepository& repo, const Ledger& ledger) {
    const auto& latest = ledger.back().record;
    sameRecord(take(repo.load(latest.incident.id), "load"), latest, "api_load");
    auto page = take(repo.history(0, 16), "history");
    number(page.size(), ledger.size(), "history_size");
    // The scripted claim time may precede the wall-clock time of a save.
    std::sort(page.begin(), page.end(), [](const auto& a, const auto& b) { return a.recordVersion < b.recordVersion; });
    for (std::size_t k = 0; k < page.size(); ++k)
        sameRecord(page[k], ledger[k].record, "api_history_record");
    std::cout << "run=" << runId << " phase=" << stage << " load_version=" << latest.recordVersion
              << " incident_revision=" << latest.incident.revision << " history_matches=" << page.size() << '\n';
}

void seed(Controller& controller, WatchedStore& store, const Scenario& s, Ledger& ledger) {
    take(controller.core.reconcileAfterRestart(), "initial_reconcile");
    const auto view = take(controller.core.view(), "initial_view");
    require(view.durable && !view.repairsBlocked && !view.current && !view.visibleError, "initial_state");
    IncidentRecord expected{};
    auto& incident = expected.incident;
    incident.id = s.plan.incidentId;
    incident.detectedAt = s.at;
    incident.kind = IncidentKind::ProcessExited;
    const auto send = [&](const char* id, Version revision, const auto& payload, State state) {
        take(controller.core.enqueue({id, incident.id, revision, s.at, payload}), "seed_enqueue");
        number(take(controller.drain(), "seed_drain"), std::size_t{1}, "seed_count");
        expected.recordVersion = revision + 1;
        incident.revision = revision + 1;
        incident.status = state;
        expected.acceptedEventIds.push_back(id);
        number(store.saves.size(), ledger.size() + 1, "seed_save_count");
        saved(ledger, expected, store.saves.back());
        checkView(controller, expected, false);
        std::cout << "run=" << runId << " phase=" << stage << " event=" << id
                  << " expected_revision=" << revision << " confirmed_version=" << expected.recordVersion << '\n';
    };
    incident.evidence.push_back(s.exited);
    send("exit", 0, s.exited, State::Detected);
    incident.evidence.push_back(s.audit);
    send("audit", 1, s.audit, State::Detected);
    send("diagnose", 2, ControlEvent{ControlEventKind::BeginDiagnosis, {}, "test"}, State::Diagnosing);
    incident.plans.push_back(s.plan);
    incident.ruleAudits.push_back(s.rule);
    send("plan", 3, DiagnosisResult{incident.kind, s.plan, s.rule, "test"}, State::AwaitingApproval);
    require(store.calls.order == "PSSSS", "seed_call_order");
    checkApi(store, ledger);
    s.valid();
}

struct Counts {
    std::size_t history{}, prepared{}, claims{}, executions{}, terminations{};
    Version version{};
};

// Check every historical JSON document against the independently constructed
// aggregate. Preserve the first observed commit time when no receipt exists.
void checkArchive(sqlite3* db, Ledger& ledger, Counts& counts) {
    const auto history = query(db, "SELECT incident_id,record_version,committed_at_ms,canonical_record_json "
                                   "FROM record_history ORDER BY record_version");
    counts.history = history.size();
    number(history.size(), ledger.size(), "history_rows");
    Rows events;
    for (std::size_t k = 0; k < ledger.size(); ++k) {
        auto& entry = ledger[k];
        const auto& record = entry.record;
        const auto json = codec::Encode(record);
        const auto* at = std::get_if<Int>(&history[k].at(2));
        require(at && *at >= entry.earliest && *at <= entry.latest, "history_commit_time");
        entry.earliest = entry.latest = *at;
        match({history[k]}, {{record.incident.id, static_cast<Int>(record.recordVersion), *at, json}},
              "history_snapshot");
        if (events.size() < record.acceptedEventIds.size()) {
            events.push_back({record.acceptedEventIds.back(), record.incident.id, eventDigest(json), *at});
        }
        number(events.size(), record.acceptedEventIds.size(), "accepted_event_prefix");
    }
    match(query(db, "SELECT event_id,incident_id,canonical_payload_hash,accepted_at_ms FROM accepted_events "
                    "ORDER BY rowid"), events, "accepted_events");
}

// Compare all 13 tables, including SQLite storage classes, NULLs and links.
// JSON fragments are projected from expected data, never from the database under test.
Counts checkSql(sqlite3* db, const fs::path& path, Ledger& ledger) {
    Counts counts;
    checkArchive(db, ledger, counts);
    const auto& record = ledger.back().record;
    const auto& i = record.incident;
    const auto& plan = i.plans.at(0);
    const auto& rule = i.ruleAudits.at(0);
    const auto json = codec::Encode(record);
    const auto fragments = query(db,
        "SELECT json_extract(?1,'$.incident.evidence[0]'), json_extract(?1,'$.incident.evidence[1]'),"
        "json_extract(?1,'$.incident.plans[0].expectedProcess'),json_extract(?1,'$.incident.ruleAudits[0]'),"
        "json_extract(?1,'$.executions[0].resultingProcess')", &json).at(0);
    const char* state = i.status == State::Verifying ? "Verifying" :
                        i.status == State::Diagnosing ? "Diagnosing" : "AwaitingApproval";
    const auto incident = query(db, "SELECT incident_id,target_key,record_version,incident_revision,status,kind,"
                                    "detected_at_ms,closed_at_ms,unresolved_effects FROM incidents");
    match(incident, {{i.id, path.u8string(), static_cast<Int>(record.recordVersion), static_cast<Int>(i.revision),
                      state, "ProcessExited", ms(i.detectedAt), nullCell, Int{0}}}, "incidents");
    counts.version = static_cast<Version>(std::get<Int>(incident[0][2]));
    match(query(db, "SELECT * FROM evidence ORDER BY rowid"),
          {{i.id, i.evidence.at(0).id, ms(i.evidence[0].observedAt), "Process", fragments[0]},
           {i.id, i.evidence.at(1).id, ms(i.evidence[1].observedAt), "Database", fragments[1]}}, "evidence");
    match(query(db, "SELECT * FROM plans"),
          {{i.id, plan.id, static_cast<Int>(plan.revision), "StartStoppedOwnedTarget", fragments[2],
            ms(plan.createdAt), ms(plan.expiresAt), plan.explanation}}, "plans");
    match(query(db, "SELECT * FROM plan_evidence ORDER BY rowid"),
          {{i.id, plan.id, Int{1}, "exit"}, {i.id, plan.id, Int{1}, "audit"}}, "plan_evidence");
    match(query(db, "SELECT * FROM rule_audits"),
          {{"plan", i.id, rule.rulesetVersion, rule.matchedRuleId.value(), ms(rule.evaluatedAt), fragments[3]}},
          "rule_audits");

    Rows approvals, attempts, claims, executions, retired;
    if (!record.attempts.empty()) {
        const auto& a = i.approvals.at(0);
        const auto& attempt = record.attempts[0];
        approvals.push_back({a.id, a.incidentId, a.planId, static_cast<Int>(a.planRevision),
                             static_cast<Int>(a.incidentRevision), "Approve", ms(a.decidedAt), a.operatorLabel});
        const bool claimed = attempt.dispatchClaimedAt.has_value();
        const Cell claimAt = claimed ? Cell{ms(*attempt.dispatchClaimedAt)} : Cell{nullCell};
        attempts.push_back({attempt.id, attempt.incidentId, attempt.planId, static_cast<Int>(attempt.planRevision),
                            attempt.approvalId, claimed ? "Succeeded" : "Prepared", ms(attempt.preparedAt), claimAt});
        if (claimed) {
            claims.push_back({attempt.id, Int{5}, claimAt});
            const auto& x = record.executions.at(0);
            executions.push_back({x.attemptId, "Applied", fragments[4], nullCell, ms(x.finishedAt)});
        }
        if (!record.preparedTerminations.empty()) {
            const auto& end = record.preparedTerminations[0];
            retired.push_back({end.attemptId, ms(end.terminatedAt), Int{5}, end.reasonCode});
        }
    }
    match(query(db, "SELECT * FROM approvals"), approvals, "approvals");
    const auto live = query(db, "SELECT * FROM attempts");
    match(live, attempts, "attempts");
    if (!live.empty() && std::get<std::string>(live[0][5]) == "Prepared") counts.prepared = live.size();
    const auto dispatch = query(db, "SELECT * FROM dispatch_claims");
    const auto results = query(db, "SELECT * FROM execution_observations");
    const auto ends = query(db, "SELECT * FROM prepared_attempt_terminations");
    match(dispatch, claims, "dispatch_claims");
    match(results, executions, "execution_observations");
    match(ends, retired, "prepared_terminations");
    match(query(db, "SELECT * FROM verification_batches"), {}, "verification_batches");
    counts.claims = dispatch.size();
    counts.executions = results.size();
    counts.terminations = ends.size();
    std::cout << "run=" << runId << " phase=" << stage << " sql_version=" << counts.version
              << " revision=" << i.revision << " state=" << state << " history=" << counts.history
              << " events=" << record.acceptedEventIds.size() << " approvals=" << approvals.size()
              << " prepared=" << counts.prepared << " claims=" << counts.claims << " executions=" << counts.executions
              << " terminations=" << counts.terminations << " verifications=0 canonical_json=match\n";
    return counts;
}

bool reopenIncident(const fs::path& path, const Rows& before, Ledger& ledger, Counts& counts) {
    const bool sound = readOnly(path, before, [&](sqlite3* db) { counts = checkSql(db, path, ledger); });
    SqliteIncidentRepository reopened(config(path));
    checkApi(reopened, ledger);
    return sound;
}

void expectCalls(const WatchedStore& store, const char* order) {
    const auto& c = store.calls;
    std::cout << "run=" << runId << " phase=" << stage << " order=" << c.order
              << " save_calls=" << store.saves.size() << " load_calls=" << c.loads
              << " claim_calls=" << c.claims << " observe_calls=" << c.observations
              << " retire_calls=" << c.terminations << '\n';
    if (c.order != order) throw Failure{"repository_call_order", order, c.order};
}

bool blockedView(Controller& controller, const IncidentRecord& confirmed) {
    const auto view = take(controller.core.view(), "uncertain_view");
    require(!view.durable && view.repairsBlocked && view.visibleError &&
            view.visibleError->code == ErrorCode::OutcomeUncertain && view.current, "blocked_view");
    sameRecord(*view.current, confirmed, "last_confirmed_record");
    std::cout << "run=" << runId << " phase=" << stage << " visible=OutcomeUncertain durable=" << view.durable
              << " repairsBlocked=" << view.repairsBlocked << " published=" << view.current->recordVersion << '\n';
    return view.repairsBlocked;
}

IncidentRecord expectedPreparation(const IncidentRecord& prior, const Scenario& s) {
    auto next = prior;
    next.recordVersion = 5;
    next.incident.approvals.push_back(s.approval);
    next.attempts.push_back({"attempt-a", s.plan.incidentId, s.plan.id, s.plan.revision, s.approval.id,
                             AttemptStatus::Prepared, s.at, {}});
    next.acceptedEventIds.push_back("accept");
    return next;
}

void controlResult(WatchedStore& store, Controller& controller, Ledger& ledger, const Scenario& s,
                   const Result<std::size_t>& result, const IncidentRecord& prepared) {
    number(take(result, "control_drain"), std::size_t{1}, "control_processed");
    expectCalls(store, "SLCOLS");
    require(store.saves.size() == 2 && store.calls.loads == 2 && store.calls.claims == 1 &&
            store.calls.observations == 1 && store.dispatch && !store.retirement, "control_counters");
    saved(ledger, prepared, store.saves.at(0));
    const auto claim = take(*store.dispatch, "claim_receipt");
    require(claim.attemptId == "attempt-a" && claim.incidentId == s.plan.incidentId &&
            claim.recordVersion == 6 && claim.claimedAt == s.at, "claim_fields");
    auto executing = prepared;
    executing.recordVersion = 6;
    executing.incident.revision = 5;
    executing.incident.status = State::Executing;
    executing.attempts[0].status = AttemptStatus::Dispatching;
    executing.attempts[0].dispatchClaimedAt = s.at;
    ledger.push_back({executing, ms(s.at), ms(s.at)});

    auto verifying = executing;
    verifying.recordVersion = 7;
    verifying.incident.revision = 6;
    verifying.incident.status = State::Verifying;
    verifying.attempts[0].status = AttemptStatus::Succeeded;
    verifying.executions.push_back({"attempt-a", ExecutionOutcome::Applied, controller.process.running, {}, s.at});
    verifying.acceptedEventIds.push_back("result-attempt-a");
    saved(ledger, verifying, store.saves.at(1));
    checkView(controller, verifying, true);
    std::cout << "run=" << runId << " phase=" << stage << " save=SaveReceipt prepared_version="
              << std::get<SaveReceipt>(store.saves.at(0).result).recordVersion
              << " dispatch_version=" << claim.recordVersion << " processPending=" << std::get<std::size_t>(result)
              << " execution=Applied state=Verifying version=" << store.saves.at(1).candidate.recordVersion
              << " revision=" << store.saves.at(1).candidate.incident.revision << '\n';
}

void faultResult(WatchedStore& store, Controller& controller, Ledger& ledger, const IncidentRecord& prepared,
                 const Result<std::size_t>& result, Probe& probe, Outcome& out) {
    expectCalls(store, "S");
    number(store.saves.size(), std::size_t{1}, "approval_saves");
    const auto& call = store.saves.front();
    number(call.expected, Version{4}, "approval_expected");
    sameRecord(call.candidate, prepared, "prepared_candidate");
    const bool saveError = uncertain(call.result, "approval_save");
    const bool drainError = uncertain(result, "approval_drain");
    out.error = saveError && drainError;
    out.success = std::holds_alternative<SaveReceipt>(call.result) || std::holds_alternative<std::size_t>(result);
    require(!out.success, "no_success_value");
    const auto& confirmed = ledger.back().record;
    out.blocked = blockedView(controller, confirmed);
    std::cout << "run=" << runId << " phase=" << stage << " expected=" << call.expected
              << " candidate=" << call.candidate.recordVersion << " save=OutcomeUncertain receipt=absent"
              << " processPending=OutcomeUncertain count=absent\n";

    stage = "incident_blocked_drain";
    const int statements = probe.traced();
    uncertain(controller.drain(), "second_drain");
    require(blockedView(controller, confirmed), "still_blocked");
    number(probe.traced(), statements, "no_additional_sql");
    expectCalls(store, "S");
    require(store.saves.size() == 1 && !store.calls.loads && !store.calls.claims && !store.calls.observations &&
            !store.dispatch && !store.retirement, "no_retry_or_execution");
    out.measure(probe);
    out.claims = store.calls.claims;
    out.executions = store.calls.observations;
    ledger.push_back({call.candidate, ms(call.earliest), ms(call.latest)});
}

void restart(const fs::path& path, const Rows& before, Ledger& ledger, Outcome& out) {
    stage = "incident_reconcile";
    onWriter<WatchedStore>(path, [&](WatchedStore& store, sqlite3* db) {
        const auto when = wall();
        Controller controller(store, when);
        const auto changes = sqlite3_total_changes64(db);
        take(controller.core.reconcileAfterRestart(), "reconcile_prepared");
        idle(db);
        // Termination, trigger update, archive, then incident update, event and archive.
        const auto delta = sqlite3_total_changes64(db) - changes;
        number(delta, Int{6}, "reconcile_row_changes");
        expectCalls(store, "PTLS");
        require(store.calls.terminations == 1 && store.retirement && store.saves.size() == 1 &&
                !store.calls.claims && !store.calls.observations && !store.dispatch, "retire_without_dispatch");
        auto retired = ledger.back().record;
        retired.recordVersion = 6;
        retired.preparedTerminations.push_back({"attempt-a", when, "ControllerRestart"});
        const auto receipt = take(*store.retirement, "termination_receipt");
        require(receipt.committedAt == when, "termination_timestamp");
        appendReceipt(ledger, retired, receipt);
        auto invalidated = retired;
        invalidated.recordVersion = 7;
        invalidated.incident.status = State::Diagnosing;
        invalidated.incident.revision = 5;
        invalidated.acceptedEventIds.push_back("invalidate-attempt-a");
        saved(ledger, invalidated, store.saves.front());
        checkView(controller, invalidated, false);
        number(take(controller.drain(), "drain_after_restart"), std::size_t{0}, "no_replayed_decision");
        expectCalls(store, "PTLS");
        number(sqlite3_total_changes64(db) - changes, delta, "no_extra_restart_writes");
        std::cout << "run=" << runId << " phase=" << stage << " reason=ControllerRestart retired_version="
                  << receipt.recordVersion << " transition=PlanInvalidated version=" << invalidated.recordVersion
                  << " row_changes=" << delta << " replay=0\n";
    });
    stage = "incident_after_restart";
    Counts after;
    const bool sound = reopenIncident(path, before, ledger, after);
    require(after.terminations == 1 && !after.claims && !after.executions, "retirement_persisted");
    out.integrity = out.integrity && sound;
}

void incidentTrial(const fs::path& path, bool fault, Outcome& out) {
    stage = fault ? "incident_inject_seed" : "incident_control_seed";
    { SqliteIncidentRepository init(config(path, SqliteOpenMode::InitializeNew)); }
    const Scenario scenario{};
    Rows before;
    Ledger ledger;
    onWriter<WatchedStore>(path, [&](WatchedStore& store, sqlite3* db) {
        Controller controller(store, scenario.at);
        seed(controller, store, scenario, ledger);
        before = schema(db);
        checkSql(db, path, ledger);
        const auto prepared = expectedPreparation(ledger.back().record, scenario);
        store.saves.clear();
        store.calls = {};
        store.inject = fault;
        stage = fault ? "incident_inject" : "incident_control";
        scenario.valid();
        Probe probe(db, fault);
        store.preparation = &probe;
        take(controller.core.enqueue({"accept", scenario.plan.incidentId, 4, scenario.at, scenario.approval}),
             "approve_once");
        const auto result = controller.drain();
        scenario.valid();
        require(store.preparation == nullptr, "expected_prepare_window");
        probe.check(false);
        if (fault) faultResult(store, controller, ledger, prepared, result, probe, out);
        else controlResult(store, controller, ledger, scenario, result, prepared);
        probe.finish();
        scenario.valid();
    });

    stage = fault ? "incident_before_restart" : "incident_control_reopen";
    Counts counts;
    const bool sound = reopenIncident(path, before, ledger, counts);
    if (!fault) {
        require(counts.claims == 1 && counts.executions == 1 && counts.history == 7, "durable_control");
        out.integrity = sound;
        return;
    }
    number(counts.claims, out.claims, "claims_vs_calls");
    number(counts.executions, out.executions, "observations_vs_results");
    require(counts.prepared == 1 && !counts.terminations && counts.history == 5 && counts.version == 5,
            "prepared_before_restart");
    out.integrity = out.integrity && sound;
    out.version = counts.version;
    out.rows = counts.history;
    out.prepared = counts.prepared;
    scenario.valid();
    restart(path, before, ledger, out);
}

void run(bool booking) {
    static_assert(sizeof(void*) == 8, "x64 required");
    number(sqlite3_libversion_number(), 3054001, "sqlite_version");
    runId = newId();
    Sandbox files;
    const char* name = booking ? "booking" : "incident";
    std::cout << "run=" << runId << " case=" << name << " sqlite=" << sqlite3_libversion() << '\n';
    Outcome result;
    for (const bool inject : {false, true}) {
        stage = inject ? "reserve_injected" : "reserve_control";
        const auto file = files.reserve(inject);
        if (booking) bookingTrial(file, inject, result);
        else incidentTrial(file, inject, result);
    }
    stage = "cleanup";
    const bool removed = files.clean();
    require(removed && result.integrity, "cleanup_and_integrity");
    std::cout << "run=" << runId << " control_removed=" << removed << " injected_removed=" << removed
              << " directory_removed=" << removed << '\n';
    std::cout << "W13_PASS case=" << name << " run=" << runId << " wal=" << result.wal
              << " injected=" << result.injected << " uncertain=" << result.error
              << " success=" << result.success << " writes=" << result.writes << " retry=" << result.retry
              << " version=" << result.version;
    if (booking) std::cout << " bookings=" << result.rows;
    else std::cout << " history=" << result.rows << " prepared=" << result.prepared
                   << " claims=" << result.claims << " executions=" << result.executions << " blocked=" << result.blocked;
    std::cout << " integrity=" << result.integrity << " cleanup=" << removed << '\n';
}

void report(const char* name, const Failure& failure) {
    std::cerr << "W13_FAIL case=" << name << " phase=" << stage << " reason=" << failure.reason
              << " expected=" << failure.expected << " actual=" << failure.actual << " run=" << runId << '\n';
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3 || std::strcmp(argv[1], "--case") != 0 ||
        (std::strcmp(argv[2], "booking") != 0 && std::strcmp(argv[2], "incident") != 0)) {
        std::cerr << "Usage: rs24_w13_tests --case booking|incident\n";
        return 2;
    }
    try {
        run(std::strcmp(argv[2], "booking") == 0);
        return 0;
    } catch (const Failure& failure) {
        report(argv[2], failure);
    } catch (const fs::filesystem_error& e) {
        report(argv[2], {"filesystem", "success", std::to_string(e.code().value())});
    } catch (const std::exception&) {
        report(argv[2], {"unexpected_exception", "normal_return", "std_exception"});
    } catch (...) {
        report(argv[2], {"unexpected_exception", "normal_return", "unknown_exception"});
    }
    return 1;
}
