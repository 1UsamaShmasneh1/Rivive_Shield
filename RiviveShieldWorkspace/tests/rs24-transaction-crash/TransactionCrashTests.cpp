#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <sqlite3.h>
#include "IncidentJsonCodecInternal.h"
#include "p3_draft.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace p3 = rivive::p3_draft;
namespace codec = rivive::rs24::incident_codec_detail;
using namespace std::chrono_literals;
using Ms = std::int64_t;
using Version = p3::Version;

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

template<class T>
T take(p3::Result<T> result, const char* operation) {
    if (auto* error = std::get_if<p3::Error>(&result))
        throw std::runtime_error(std::string(operation) + ": " + error->sanitizedMessage);
    return std::get<T>(std::move(result));
}

std::string hex(const BYTE* bytes, size_t count) {
    constexpr char digits[] = "0123456789abcdef";
    std::string value;
    for (size_t i = 0; i < count; ++i) {
        value += digits[bytes[i] >> 4];
        value += digits[bytes[i] & 15];
    }
    return value;
}

std::string newRun() {
    BYTE bytes[16]{};
    require(BCryptGenRandom(nullptr, bytes, sizeof bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0, "run ID");
    return hex(bytes, sizeof bytes);
}

using Digest = std::array<BYTE, 32>;
Digest digest(const std::string& bytes) {
    Digest result{};
    require(bytes.size() <= std::numeric_limits<ULONG>::max() && BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())), static_cast<ULONG>(bytes.size()),
        result.data(), static_cast<ULONG>(result.size())) == 0, "SHA-256");
    return result;
}

template<size_t N>
std::array<char, N> fixed(const std::string& value) {
    require(value.size() < N && value.find('\0') == std::string::npos, "invalid IPC string");
    std::array<char, N> result{};
    std::copy(value.begin(), value.end(), result.begin());
    return result;
}

struct Case {
    const char* name;
    bool booking;
    bool after;
};

constexpr Case cases[] = {
    {"booking_before_commit", true, false}, {"incident_before_commit", false, false},
    {"booking_after_commit", true, true}, {"incident_after_commit", false, true}
};

fs::path directory(const std::string& run) {
    return fs::absolute(fs::temp_directory_path() / ("rs24-crash-" + run)).lexically_normal();
}

p3::UtcTime at(Ms value) { return p3::UtcTime{std::chrono::milliseconds{value}}; }
Ms millis(p3::UtcTime time) { return time.time_since_epoch().count(); }

p3::SqliteConfiguration config(const fs::path& path, p3::SqliteOpenMode mode = p3::SqliteOpenMode::OpenExisting) {
    return {path.u8string(), 2000ms, mode};
}

// Construct the same inputs independently in all three processes. Only receipt
// times come from the incident store. Control receipts never enter the trial.
struct Fixture {
    Case test;
    std::string run;
    fs::path path;

    p3::BookingRequest request(bool second) const {
        return {(second ? "b2-" : "b1-") + run, "room-a",
            {at(second ? 3000 : 1000), at(second ? 4000 : 2000)}, second ? "candidate" : "prior"};
    }

    p3::IncidentRecord incident(bool second) const {
        p3::IncidentRecord record{};
        record.recordVersion = 1;
        auto& i = record.incident;
        i.id = "incident-" + run;
        i.revision = 1;
        i.status = p3::IncidentStatus::Detected;
        i.kind = p3::IncidentKind::Unknown;
        i.detectedAt = at(10000);
        i.evidence.push_back({"e1-" + run, i.detectedAt, p3::EvidenceKind::Failure,
            p3::Error{p3::ErrorCode::StorageUnavailable, "prior observation"}});
        record.acceptedEventIds.push_back("event1-" + run);
        if (second) {
            p3::Evidence evidence{"e2-" + run, at(12000), p3::EvidenceKind::Failure,
                p3::Error{p3::ErrorCode::StorageUnavailable, "new observation"}};
            p3::IncidentEvent event{"event2-" + run, i.id, i.revision, evidence.observedAt, evidence};
            const auto t = take(p3::IncidentStateMachine{}.apply(record, event), "apply");
            require(t.reason == "AppendObservation" && t.from == i.status && t.to == i.status &&
                t.nextRevision == 2, "unexpected transition");
            i.revision = t.nextRevision;
            i.status = t.to;
            i.evidence.push_back(evidence);
            record.acceptedEventIds.push_back(event.id);
            record.recordVersion = 2;
        }
        return record;
    }
};

struct Receipt {
    std::array<char, 80> id, room, label;
    Ms start, end, time;
    Version version;
    int created;
};

Receipt describe(const p3::Booking& b, bool created) {
    return {fixed<80>(b.id), fixed<80>(b.roomId), fixed<80>(b.syntheticLabel),
        millis(b.interval.start), millis(b.interval.end), millis(b.createdAt), b.version, created};
}

Receipt describe(const p3::SaveReceipt& saved) {
    Receipt r{};
    r.id = fixed<80>(saved.incidentId);
    r.version = saved.recordVersion;
    r.time = millis(saved.committedAt);
    return r;
}

void checkReceipt(const Fixture& f, const Receipt& r, bool second, bool snapshot = false) {
    require(r.version == (second ? 2u : 1u), "receipt version");
    if (f.test.booking) {
        const auto b = f.request(second);
        require((snapshot || r.created == 1) && r.id == fixed<80>(b.id) && r.room == fixed<80>(b.roomId) &&
            r.label == fixed<80>(b.syntheticLabel) && r.start == millis(b.interval.start) &&
            r.end == millis(b.interval.end) && r.time == (second ? 2500 : 500), "booking fields");
    } else {
        require(r.id == fixed<80>(f.incident(second).incident.id) && r.time > 0, "incident receipt");
    }
}

// SQL snapshots preserve storage class, embedded zeroes and exact REAL bits.
using Cell = std::pair<int, std::string>;
using Rows = std::vector<std::vector<Cell>>;
Cell str(const std::string& s) { return {SQLITE_TEXT, s}; }
template<class T> Cell num(T n) { return {SQLITE_INTEGER, std::to_string(n)}; }

Cell cell(sqlite3_stmt* st, int col) {
    const int type = sqlite3_column_type(st, col);
    if (type == SQLITE_NULL) return {type, {}};
    if (type == SQLITE_INTEGER) return num(sqlite3_column_int64(st, col));
    if (type == SQLITE_FLOAT) {
        const double value = sqlite3_column_double(st, col);
        return {type, std::string(reinterpret_cast<const char*>(&value), sizeof value)};
    }
    require(type == SQLITE_TEXT || type == SQLITE_BLOB, "unexpected SQL type");
    const void* bytes = type == SQLITE_TEXT ? sqlite3_column_text(st, col) : sqlite3_column_blob(st, col);
    const int n = sqlite3_column_bytes(st, col);
    require(n >= 0 && (bytes || (type == SQLITE_BLOB && n == 0)), "SQL bytes");
    return {type, n ? std::string(static_cast<const char*>(bytes), static_cast<size_t>(n)) : std::string{}};
}

class Database {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db{nullptr, sqlite3_close_v2};
public:
    explicit Database(const fs::path& path, int flags = SQLITE_OPEN_READONLY) {
        sqlite3* raw = nullptr;
        const int rc = sqlite3_open_v2(path.u8string().c_str(), &raw, flags, nullptr);
        db.reset(raw);
        require(rc == SQLITE_OK && sqlite3_db_readonly(raw, "main") == (flags == SQLITE_OPEN_READONLY),
            "independent database open");
    }

    Rows query(const std::string& sql, const std::string& json = {}) const {
        sqlite3_stmt* raw = nullptr;
        require(sqlite3_prepare_v2(db.get(), sql.c_str(), -1, &raw, nullptr) == SQLITE_OK, "prepare " + sql);
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> st(raw, sqlite3_finalize);
        if (!json.empty())
            require(sqlite3_bind_text(raw, 1, json.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK, "bind fixture");
        Rows rows;
        int rc;
        while ((rc = sqlite3_step(raw)) == SQLITE_ROW) {
            auto& row = rows.emplace_back();
            for (int c = 0; c < sqlite3_column_count(raw); ++c) row.push_back(cell(raw, c));
        }
        require(rc == SQLITE_DONE && sqlite3_finalize(st.release()) == SQLITE_OK, "read to DONE " + sql);
        return rows;
    }

    void close() {
        require(sqlite3_close(db.get()) == SQLITE_OK, "independent database close");
        db.release();
    }
};

Digest checkSchema(const Database& db, bool booking) {
    require(db.query("PRAGMA main.quick_check") == Rows{{str("ok")}}, "quick_check");
    require(db.query("PRAGMA main.foreign_key_check").empty(), "foreign_key_check");
    require(db.query("SELECT application_id,user_version,journal_mode FROM pragma_application_id,"
        "pragma_user_version,pragma_journal_mode") == Rows{{num(booking ? 0 : 1381184053), num(1), str("wal")}},
        "database identity");
    const auto schema = db.query("SELECT type,name,tbl_name,rootpage,sql FROM main.sqlite_schema ORDER BY type,name");
    std::string bytes;
    for (const auto& row : schema) {
        for (const auto& [type, value] : row)
            bytes += std::to_string(type) + ":" + std::to_string(value.size()) + ":" + value;
    }
    require(db.query("SELECT name FROM main.sqlite_schema WHERE type='table'").size() == (booking ? 2u : 13u),
        "unexpected table count");
    return digest(bytes);
}

struct Readback {
    Digest schema;
    Version version;
    size_t rows, evidence, events, history;
    Ms priorTime, lastTime;
    int opens;
};

void checkBookings(const Fixture& f, const Database& db, Readback& result, bool two) {
    require(db.query("SELECT * FROM main.rooms ORDER BY id") == Rows{{str("room-a"), str("Room A")}}, "room SQL");
    Rows expected;
    for (size_t n = 0; n < (two ? 2u : 1u); ++n) {
        const auto b = f.request(n != 0);
        expected.push_back({str(b.id), str(b.roomId), num(millis(b.interval.start)), num(millis(b.interval.end)),
            str(b.syntheticLabel), num(n ? 2500 : 500), num(n + 1)});
    }
    const auto rows = db.query("SELECT * FROM main.bookings ORDER BY request_id");
    require(rows == expected, "booking SQL fields or types");
    result.rows = rows.size();
    result.priorTime = std::stoll(rows.front()[5].second);
    result.lastTime = std::stoll(rows.back()[5].second);
}

void checkIncidents(const Fixture& f, const Database& db, Readback& result, Ms prior, Ms next) {
    const auto current = f.incident(next != 0);
    const auto& i = current.incident;
    const auto live = db.query("SELECT * FROM main.incidents ORDER BY incident_id");
    require(live == Rows{{str(i.id), str(f.path.u8string()), num(current.recordVersion), num(i.revision),
        str("Detected"), str("Unknown"), num(millis(i.detectedAt)), {SQLITE_NULL, {}}, num(0)}}, "incident SQL");
    Rows evidence, events, history;
    for (size_t n = 0; n < current.acceptedEventIds.size(); ++n) {
        const auto record = f.incident(n != 0);
        const auto json = codec::Encode(record);
        const auto hash = digest(json);
        const auto& e = record.incident.evidence.back();
        const auto metadata = db.query("SELECT json_extract(?1,'$.incident.evidence[#-1]')", json);
        require(metadata.size() == 1 && metadata[0][0].first == SQLITE_TEXT, "fixture evidence encoding");
        evidence.push_back({str(i.id), str(e.id), num(millis(e.observedAt)), str("Failure"), metadata[0][0]});
        events.push_back({str(record.acceptedEventIds.back()), str(i.id),
            str("record-sha256:" + hex(hash.data(), hash.size())), num(n ? next : prior)});
        history.push_back({str(i.id), num(record.recordVersion), num(n ? next : prior), str(json)});
    }
    const auto eRows = db.query("SELECT * FROM main.evidence ORDER BY incident_id,evidence_id");
    const auto aRows = db.query("SELECT * FROM main.accepted_events ORDER BY event_id");
    const auto hRows = db.query("SELECT * FROM main.record_history ORDER BY incident_id,record_version");
    require(eRows == evidence, "evidence SQL");
    require(aRows == events, "accepted event SQL");
    require(hRows == history, "history, canonical JSON or receipt mismatch");
    for (auto table : {"plans", "plan_evidence", "approvals", "attempts", "dispatch_claims",
            "prepared_attempt_terminations", "execution_observations", "verification_batches", "rule_audits"})
        require(db.query(std::string("SELECT * FROM main.") + table).empty(), std::string("unexpected rows: ") + table);
    result.rows = live.size();
    result.evidence = eRows.size();
    result.events = aRows.size();
    result.history = hRows.size();
    result.priorTime = std::stoll(hRows.front()[2].second);
    result.lastTime = std::stoll(hRows.back()[2].second);
}

// OpenExisting is always the first SQLite open. Keep it alive during the
// independent read-only WAL read. Both connections close before the next pass.
Readback inspect(const Fixture& f, Ms prior, Ms next) {
    Readback result{};
    const bool two = next != 0;
    if (f.test.booking) {
        p3::SqliteBookingRepository repo(config(f.path));
        const auto rooms = take(repo.listRooms(), "listRooms");
        require(rooms.size() == 1 && rooms[0].id == "room-a" && rooms[0].name == "Room A", "room API");
        const auto snapshot = take(repo.snapshot(), "snapshot");
        require(snapshot.bookings.size() == (two ? 2u : 1u), "snapshot count");
        for (size_t n = 0; n < snapshot.bookings.size(); ++n)
            checkReceipt(f, describe(snapshot.bookings[n], false), n != 0, true);
        result.version = snapshot.revision;
        Database db(f.path);
        result.schema = checkSchema(db, true);
        checkBookings(f, db, result, two);
        db.close();
    } else {
        p3::SqliteIncidentRepository repo(config(f.path));
        const auto current = f.incident(two);
        const auto loaded = take(repo.load(current.incident.id), "load");
        require(codec::Encode(loaded) == codec::Encode(current), "load canonical record");
        auto records = take(repo.history(0, 10), "history");
        std::sort(records.begin(), records.end(), [](const auto& a, const auto& b) {
            return a.recordVersion < b.recordVersion;
        });
        require(records.size() == (two ? 2u : 1u), "history size");
        for (size_t n = 0; n < records.size(); ++n)
            require(codec::Encode(records[n]) == codec::Encode(f.incident(n != 0)), "API history contents");
        result.version = loaded.recordVersion;
        Database db(f.path);
        result.schema = checkSchema(db, false);
        checkIncidents(f, db, result, prior, next);
        db.close();
    }
    require(result.version == (two ? 2u : 1u) && result.priorTime == prior &&
        result.lastTime == (two ? next : prior), "readback version or time");
    result.opens = 1;
    return result;
}

Readback prepare(const Fixture& f, bool control) {
    Receipt prior{}, next{};
    const auto fresh = config(f.path, p3::SqliteOpenMode::InitializeNew);
    if (f.test.booking) {
        { p3::SqliteBookingRepository init(fresh); }
        Database rooms(f.path, SQLITE_OPEN_READWRITE);
        rooms.query("PRAGMA foreign_keys=ON");
        rooms.query("INSERT INTO rooms(id,name) VALUES('room-a','Room A')");
        rooms.close();
        p3::SqliteBookingRepository repo(config(f.path));
        const auto first = take(repo.createIfAvailable(f.request(false), at(500)), "seed booking");
        prior = describe(first.booking, first.created);
        if (control) {
            const auto second = take(repo.createIfAvailable(f.request(true), at(2500)), "control booking");
            next = describe(second.booking, second.created);
        }
    } else {
        p3::SqliteIncidentRepository repo(fresh);
        prior = describe(take(repo.save(f.incident(false), 0), "seed incident"));
        if (control) next = describe(take(repo.save(f.incident(true), 1), "control incident"));
    }
    checkReceipt(f, prior, false);
    if (control) checkReceipt(f, next, true);
    auto result = inspect(f, prior.time, next.time);
    std::cout << (control ? "CONTROL" : "BASE") << " id=" << prior.id.data() << " prior_ms=" << prior.time
              << " version=" << result.version << " last_ms=" << result.lastTime
              << " reopened=1 api=1 typed_rows=1 quick_check=ok foreign_key_check=0\n";
    return result;
}

// Each child gets a new, single-use named mapping. There are no path, PID
// or handle arguments. The parent fills the ticket before resuming the child.
struct Ticket {
    std::array<char, 33> run;
    std::array<char, 32> name;
    std::array<char, 1024> path;
    DWORD parent, child;
    bool reader;
};

struct Write {
    int op;
    std::array<char, 32> table;
    sqlite3_int64 rowid;
};

struct Observation {
    std::array<Write, 4> writes;
    size_t count;
    unsigned begins, prepares, executions, commits, rollbacks;
    bool invalid, confirmed, autocommit;
    Receipt receipt;
    ULONGLONG signaled;
};

struct Message {
    Ticket request, reply;
    Readback base, readback;
    Ms next;
    Observation observed;
    bool complete;
};
static_assert(std::is_trivial_v<Message>);

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (value) CloseHandle(value); }
    void close() {
        require(CloseHandle(value) != FALSE, "CloseHandle");
        value = nullptr;
    }
};

class Channel {
    Handle mapping, ready;
    Message* view = nullptr;
public:
    Channel(const std::string& run, bool reader, bool create) {
        const std::wstring name = L"Local\\RS24-" + std::wstring(run.begin(), run.end()) +
            (reader ? L"-reader" : L"-worker");
        const auto event = name + L"-ready";
        if (create) {
            mapping.value = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Message), name.c_str());
            require(mapping.value && GetLastError() != ERROR_ALREADY_EXISTS, "fresh mapping");
            ready.value = CreateEventW(nullptr, TRUE, FALSE, event.c_str());
            require(ready.value && GetLastError() != ERROR_ALREADY_EXISTS, "fresh event");
        } else {
            mapping.value = OpenFileMappingW(FILE_MAP_WRITE, FALSE, name.c_str());
            ready.value = OpenEventW(EVENT_MODIFY_STATE, FALSE, event.c_str());
            if (!mapping.value || !ready.value) return;
        }
        auto* data = MapViewOfFile(mapping.value, FILE_MAP_WRITE, 0, 0, sizeof(Message));
        require(data != nullptr, "MapViewOfFile");
        view = create ? new(data) Message{} : static_cast<Message*>(data);
    }
    ~Channel() { if (view) UnmapViewOfFile(view); }
    bool connected() const { return view != nullptr; }
    Message& message() const { return *view; }
    HANDLE event() const { return ready.value; }
    void close() {
        require(UnmapViewOfFile(view) != FALSE, "unmap");
        view = nullptr;
        ready.close();
        mapping.close();
    }
};

Ticket ticket(const Fixture& f, DWORD parent, DWORD child, bool reader) {
    return {fixed<33>(f.run), fixed<32>(f.test.name), fixed<1024>(f.path.u8string()), parent, child, reader};
}

void checkTicket(const Ticket& a, const Ticket& b) {
    require(a.parent && a.child && a.parent != a.child && a.parent == b.parent && a.child == b.child &&
        a.reader == b.reader && a.run == b.run && a.name == b.name && a.path == b.path, "IPC identity");
}

// The static initializer exists only while constructing this process's one
// repository. The booking schema check also opens a throwaway memory database.
class Capture {
    inline static Capture* active = nullptr;
    std::wstring target;
    sqlite3* writer = nullptr;
    unsigned matches = 0;
    bool failed = false;
    static int capture(sqlite3* db, char**, const sqlite3_api_routines*) noexcept {
        try {
            const char* name = sqlite3_db_filename(db, "main");
            if (name && *name && std::strcmp(name, ":memory:") != 0 &&
                _wcsicmp(fs::u8path(name).lexically_normal().c_str(), active->target.c_str()) == 0) {
                ++active->matches;
                active->writer = db;
            }
        } catch (...) { active->failed = true; }
        return SQLITE_OK;
    }
    static auto entry() { return reinterpret_cast<void(*)()>(capture); }
public:
    explicit Capture(const fs::path& path) : target(path.wstring()) {
        require(!active && sqlite3_auto_extension(entry()) == SQLITE_OK, "auto extension");
        active = this;
    }
    ~Capture() {
        if (active == this) {
            sqlite3_cancel_auto_extension(entry());
            active = nullptr;
        }
    }
    sqlite3* finish() {
        require(sqlite3_cancel_auto_extension(entry()) == 1, "cancel auto extension");
        active = nullptr;
        require(!failed && matches == 1 && writer && sqlite3_get_autocommit(writer), "single idle writer");
        return writer;
    }
};

bool ordered(const Observation& o, bool booking) noexcept {
    const auto is = [&](size_t n, int op, const char* table) {
        const auto& w = o.writes[n];
        return w.op == op && w.rowid > 0 && std::strncmp(w.table.data(), table, w.table.size()) == 0;
    };
    if (booking) return o.count == 1 && is(0, SQLITE_INSERT, "bookings");
    return o.count == 4 && is(0, SQLITE_INSERT, "evidence") && is(1, SQLITE_UPDATE, "incidents") &&
        is(2, SQLITE_INSERT, "accepted_events") && is(3, SQLITE_INSERT, "record_history");
}

void checkObservation(const Fixture& f, const Observation& o) {
    const unsigned commits = f.test.after ? 1u : 0u;
    require(!o.invalid && ordered(o, f.test.booking) && o.begins == 1 && o.prepares == 1 &&
        o.executions == commits && o.commits == commits && !o.rollbacks && o.confirmed == f.test.after &&
        o.autocommit == f.test.after, "wrong transaction boundary, writes or confirmation");
    if (o.confirmed) checkReceipt(f, o.receipt, true);
    else require(!o.receipt.version && !o.receipt.time, "unexpected result before COMMIT");
}

// Callbacks only record bounded data. W11 signals and stays inside prepare;
// W12 cannot signal here, even when the commit hook fires.
struct Monitor {
    const Case& test;
    Channel& channel;
    Observation& o;

    [[noreturn]] void park() noexcept {
        o.signaled = GetTickCount64();
        channel.message().complete = true;
        if (!SetEvent(channel.event())) std::_Exit(90);
        // Our own process handle cannot signal while this thread is alive.
        const DWORD wait = WaitForSingleObject(GetCurrentProcess(), 25000);
        std::_Exit(wait == WAIT_TIMEOUT ? 91 : 92);
    }

    static int trace(unsigned, void* ctx, void*, void* detail) noexcept {
        auto& obs = static_cast<Monitor*>(ctx)->o;
        const auto* sql = static_cast<const char*>(detail);
        if (!sql) obs.invalid = true;
        else if (std::strcmp(sql, "BEGIN IMMEDIATE") == 0 || std::strcmp(sql, "BEGIN IMMEDIATE;") == 0) {
            if (++obs.begins != 1 || obs.count || obs.prepares) obs.invalid = true;
        } else if (std::strcmp(sql, "COMMIT") == 0 || std::strcmp(sql, "COMMIT;") == 0) {
            if (++obs.executions != 1 || obs.prepares != 1) obs.invalid = true;
        }
        return 0;
    }
    static void update(void* ctx, int op, const char* db, const char* table, sqlite3_int64 rowid) noexcept {
        auto& obs = static_cast<Monitor*>(ctx)->o;
        if (!db || std::strcmp(db, "main") || !table || obs.count >= obs.writes.size() ||
            std::strlen(table) >= obs.writes[0].table.size() || obs.begins != 1 || obs.prepares) {
            obs.invalid = true;
            return;
        }
        auto& w = obs.writes[obs.count++];
        w.op = op;
        w.rowid = rowid;
        std::memcpy(w.table.data(), table, std::strlen(table) + 1);
    }
    static int authorize(void* ctx, int action, const char* arg, const char*, const char*, const char*) noexcept {
        if (action == SQLITE_TRANSACTION && arg && std::strcmp(arg, "COMMIT") == 0) {
            auto& m = *static_cast<Monitor*>(ctx);
            auto& obs = m.o;
            if (++obs.prepares != 1 || obs.begins != 1 || obs.commits || obs.rollbacks ||
                obs.executions || !ordered(obs, m.test.booking)) obs.invalid = true;
            if (!m.test.after) m.park();
        }
        return SQLITE_OK;
    }
    static int commit(void* ctx) noexcept {
        auto& obs = static_cast<Monitor*>(ctx)->o;
        if (++obs.commits != 1 || obs.executions != 1) obs.invalid = true;
        return 0;
    }
    static void rollback(void* ctx) noexcept { ++static_cast<Monitor*>(ctx)->o.rollbacks; }
};

struct Hooks {
    sqlite3* db;
    void attach(Monitor& monitor) const {
        require(sqlite3_trace_v2(db, SQLITE_TRACE_STMT, Monitor::trace, &monitor) == SQLITE_OK &&
            sqlite3_set_authorizer(db, Monitor::authorize, &monitor) == SQLITE_OK, "install observers");
        sqlite3_update_hook(db, Monitor::update, &monitor);
        sqlite3_commit_hook(db, Monitor::commit, &monitor);
        sqlite3_rollback_hook(db, Monitor::rollback, &monitor);
    }
    ~Hooks() {
        sqlite3_set_authorizer(db, nullptr, nullptr);
        sqlite3_trace_v2(db, 0, nullptr, nullptr);
        sqlite3_update_hook(db, nullptr, nullptr);
        sqlite3_commit_hook(db, nullptr, nullptr);
        sqlite3_rollback_hook(db, nullptr, nullptr);
    }
};

template<class Store, class Save>
void writeOnce(const Fixture& f, Channel& channel, Save save) {
    Capture capture(f.path);
    Store repo(config(f.path));
    auto* db = capture.finish();
    auto& o = channel.message().observed;
    Monitor monitor{f.test, channel, o};
    Hooks hooks{db};
    hooks.attach(monitor);
    o.receipt = save(repo);
    require(f.test.after, "W11 returned from save");
    o.autocommit = sqlite3_get_autocommit(db) != 0;
    checkReceipt(f, o.receipt, true);
    o.confirmed = true;
    checkObservation(f, o);
    monitor.park(); // repo and the borrowed connection are still alive
}

void worker(const Fixture& f, Channel& channel) {
    if (f.test.booking) {
        const auto request = f.request(true);
        writeOnce<p3::SqliteBookingRepository>(f, channel, [&](auto& repo) {
            const auto result = take(repo.createIfAvailable(request, at(2500)), "createIfAvailable");
            return describe(result.booking, result.created);
        });
    } else {
        const auto candidate = f.incident(true);
        writeOnce<p3::SqliteIncidentRepository>(f, channel, [&](auto& repo) {
            return describe(take(repo.save(candidate, 1), "save"));
        });
    }
}

void checkReadback(const Fixture& f, const Readback& base, Ms next, const Readback& r) {
    const size_t expected = f.test.after ? 2u : 1u;
    require(r.schema == base.schema && r.version == expected && r.priorTime == base.priorTime &&
        r.lastTime == (f.test.after ? next : base.priorTime), "reopened schema, version or timestamp");
    if (f.test.booking) require(r.rows == expected, "booking count");
    else require(r.rows == 1 && r.history == expected && r.events == expected && r.evidence == expected,
        "incident counts");
}

int child(const Fixture& f, bool reader, Channel& channel) {
    auto& msg = channel.message();
    const auto id = ticket(f, msg.request.parent, GetCurrentProcessId(), reader);
    checkTicket(id, msg.request);
    require(!msg.complete && msg.base.version == 1 && msg.base.priorTime > 0, "invalid start state");
    msg.reply = id;
    if (!reader) {
        worker(f, channel);
        throw std::runtime_error("worker returned");
    }
    require((msg.next > 0) == f.test.after, "reader receipt input");
    for (int n = 0; n < 2; ++n) {
        auto result = inspect(f, msg.base.priorTime, msg.next);
        checkReadback(f, msg.base, msg.next, result);
        result.opens += msg.readback.opens;
        msg.readback = result;
    }
    msg.complete = true;
    require(SetEvent(channel.event()) != FALSE, "reader report");
    channel.close();
    return 0;
}

// Retain both process handles through readback. A job covers parent death,
// including a CTest timeout. Failure cleanup never uses a success exit code.
class Process {
    Handle job, process;
    DWORD pid = 0;
public:
    ~Process() {
        if (process.value && WaitForSingleObject(process.value, 0) != WAIT_OBJECT_0) {
            TerminateProcess(process.value, 99);
            if (WaitForSingleObject(process.value, 5000) != WAIT_OBJECT_0)
                std::cerr << "RS24_CRASH_FAIL cleanup wait pid=" << pid << '\n';
        }
    }

    void launch(const Fixture& f, Channel& channel, const Readback& base, bool reader, Ms next) {
        job.value = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        require(job.value && SetInformationJobObject(job.value, JobObjectExtendedLimitInformation,
            &limits, sizeof limits), "kill-on-close job");
        std::wstring exe(32768, L'\0');
        const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        require(n && n < exe.size(), "executable path");
        exe.resize(n);
        // The only variable argument is a validated lowercase hex token.
        std::wstring command = L"\"" + exe + (reader ? L"\" --reader " : L"\" --worker ") +
            std::wstring(f.run.begin(), f.run.end());
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        PROCESS_INFORMATION info{};
        require(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED,
            nullptr, nullptr, &startup, &info) != FALSE, "CreateProcessW");
        process.value = info.hProcess;
        pid = info.dwProcessId;
        Handle thread;
        thread.value = info.hThread;
        require(pid && pid != GetCurrentProcessId() && GetProcessId(process.value) == pid, "child PID");
        require(AssignProcessToJobObject(job.value, process.value) != FALSE, "assign owned process");
        auto& msg = channel.message();
        msg.request = ticket(f, GetCurrentProcessId(), pid, reader);
        msg.base = base;
        msg.next = next;
        require(ResumeThread(thread.value) == 1, "resume");
        thread.close();
    }

    DWORD id() const { return pid; }

    DWORD exitCode() const {
        DWORD code = STILL_ACTIVE;
        require(GetExitCodeProcess(process.value, &code) != FALSE, "GetExitCodeProcess");
        return code;
    }

    void waitForReport(const Fixture& f, Channel& channel, bool reader) const {
        // Reader may have already exited successfully by the time we wake.
        const HANDLE handles[] = {channel.event(), process.value};
        const DWORD rc = WaitForMultipleObjects(2, handles, FALSE, 15000);
        if (rc != WAIT_OBJECT_0)
            throw std::runtime_error(std::string(reader ? "reader" : "worker") + " missing signal wait=" +
                std::to_string(rc) + " exit=" + std::to_string(exitCode()));
        const auto& msg = channel.message();
        require(msg.complete && pid == GetProcessId(process.value), "incomplete IPC report");
        checkTicket(ticket(f, GetCurrentProcessId(), pid, reader), msg.reply);
    }

    DWORD stopWriter(DWORD code) const {
        require(GetProcessId(process.value) == pid && WaitForSingleObject(process.value, 0) == WAIT_TIMEOUT &&
            exitCode() == STILL_ACTIVE, "worker already exited");
        require(TerminateProcess(process.value, code) != FALSE, "TerminateProcess");
        require(WaitForSingleObject(process.value, 5000) == WAIT_OBJECT_0, "worker death timeout");
        const DWORD actual = exitCode();
        require(actual == code, "worker exit mismatch " + std::to_string(actual));
        return actual;
    }

    void finishReader() const {
        require(WaitForSingleObject(process.value, 5000) == WAIT_OBJECT_0 && exitCode() == 0, "reader exit");
    }

    void close() {
        process.close();
        job.close();
    }
};

void logObservation(const Observation& o) {
    std::cout << "BEGIN IMMEDIATE=" << o.begins << " writes=" << o.count;
    for (size_t i = 0; i < o.count; ++i) {
        const auto& w = o.writes[i];
        std::cout << (w.op == SQLITE_INSERT ? " INSERT" : " UPDATE") << ":main." << w.table.data()
                  << ":rowid=" << w.rowid;
    }
    std::cout << " prepare_commit=" << o.prepares << " execute_commit=" << o.executions
              << " commit_hook=" << o.commits << " rollback_hook=" << o.rollbacks
              << " barrier=" << (o.confirmed ? "api_return" : "authorizer")
              << " tick_ms=" << o.signaled << " confirmed=" << o.confirmed << '\n';
    if (o.confirmed) {
        const auto& r = o.receipt;
        std::cout << "RESULT autocommit=" << o.autocommit << " id=" << r.id.data() << " version=" << r.version;
        if (r.created)
            std::cout << " created=" << r.created << " room=" << r.room.data() << " start=" << r.start
                      << " end=" << r.end << " label=" << r.label.data() << " created_at_ms=" << r.time;
        else std::cout << " committed_at_ms=" << r.time;
        std::cout << '\n';
    }
}

void runCase(const Case& test) {
    const auto run = newRun();
    const auto dir = directory(run);
    const Fixture f{test, run, dir / "trial.db"};
    const Fixture control{test, run, dir / "control.db"};
    const DWORD parent = GetCurrentProcessId();
    require(fs::create_directory(dir), "fresh run directory");
    try {
        std::cout << "CASE " << test.name << " run=" << run << " parent=" << parent
                  << " sqlite=" << sqlite3_libversion() << '\n';
        prepare(control, true);
        const auto base = prepare(f, false);
        if (test.booking) std::cout << "TARGET createIfAvailable id=" << f.request(true).id << " room=room-a\n";
        else std::cout << "TARGET save expected=1 event=event2-" << run << " evidence=e2-" << run << '\n';

        Process writer, reader;
        Channel input(run, false, true);
        writer.launch(f, input, base, false, 0);
        std::cout << "WORKER pid=" << writer.id() << " OpenExisting" << std::endl;
        writer.waitForReport(f, input, false);
        const auto obs = input.message().observed;
        checkObservation(f, obs);
        require(GetTickCount64() - obs.signaled < 15000, "stale worker signal");
        const auto code = writer.stopWriter(test.after ? 112 : 111);
        logObservation(obs);
        std::cout << "STOP pid=" << writer.id() << " exit=" << code << " tick_ms=" << GetTickCount64() << '\n';
        input.close();

        // No intervening database open, sidecar manipulation or request replay.
        Channel output(run, true, true);
        reader.launch(f, output, base, true, obs.receipt.time);
        require(reader.id() != writer.id(), "reused worker PID");
        std::cout << "READER pid=" << reader.id() << std::endl;
        reader.waitForReport(f, output, true);
        reader.finishReader();
        const auto r = output.message().readback;
        require(r.opens == 2, "missing second reopen");
        checkReadback(f, base, obs.receipt.time, r);
        std::cout << "READBACK opens=" << r.opens << " version=" << r.version << " rows=" << r.rows
                  << " evidence=" << r.evidence << " events=" << r.events << " history=" << r.history
                  << " prior_ms=" << r.priorTime << " last_ms=" << r.lastTime
                  << " api=1 readonly=1 typed_rows=1 schema=1 identity=1 quick_check=ok foreign_key_check=0\n";
        output.close();
        reader.close();
        writer.close();
        require(fs::remove(f.path) && fs::remove(control.path) && fs::remove(dir) && !fs::exists(dir), "cleanup");
        std::cout << "RS24_CRASH_PASS case=" << test.name << " run=" << run << " parent=" << parent
                  << " worker=" << writer.id() << " reader=" << reader.id() << " exit=" << code
                  << " writes=" << obs.count << " confirmed=" << obs.confirmed << " version=" << r.version
                  << " integrity=1 cleanup=1" << std::endl;
    } catch (...) {
        std::cerr << "Preserved run path: " << dir.u8string() << '\n';
        throw;
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3) {
            const std::string mode = argv[1], arg = argv[2];
            if (mode == "--case") {
                for (const auto& test : cases) {
                    if (arg == test.name) {
                        runCase(test);
                        return 0;
                    }
                }
            } else if ((mode == "--worker" || mode == "--reader") && arg.size() == 32 &&
                arg.find_first_not_of("0123456789abcdef") == std::string::npos) {
                const bool reader = mode == "--reader";
                Channel channel(arg, reader, false);
                if (!channel.connected()) {
                    std::cerr << "RS24_CRASH_FAIL missing parent channel\n";
                    return 2;
                }
                const auto& request = channel.message().request;
                for (const auto& test : cases) {
                    if (request.name == fixed<32>(test.name)) {
                        return child({test, arg, directory(arg) / "trial.db"}, reader, channel);
                    }
                }
            }
        }
        std::cerr << "RS24_CRASH_FAIL invalid arguments: expected --case <registered_case>\n";
        return 2;
    } catch (const std::exception& ex) {
        std::cerr << "RS24_CRASH_FAIL " << ex.what() << '\n';
    } catch (...) {
        std::cerr << "RS24_CRASH_FAIL unexpected exception\n";
    }
    return 1;
}
