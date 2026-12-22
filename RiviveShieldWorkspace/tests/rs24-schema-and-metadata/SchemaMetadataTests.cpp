#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <sqlite3.h>
#include "IncidentJsonCodecInternal.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {
using namespace rivive::p3_draft;
namespace codec = rivive::rs24::incident_codec_detail;
namespace fs = std::filesystem;
using Path = fs::path;
using Store = SqliteIncidentRepository;
using Int = sqlite3_int64;
using Text = std::string;
using Bytes = std::vector<unsigned char>;
using Cell = std::variant<std::monostate, Int, Text, Bytes, double>;
using Row = std::vector<Cell>;
using Rows = std::vector<Row>;
using Tables = std::map<Text, Rows>;
using Records = std::vector<IncidentRecord>;
using Receipts = std::vector<SaveReceipt>;
constexpr std::string_view cases[] = {
    "newer_schema", "unrelated_schema", "truncated_json", "oversized_json", "id_mismatch", "unknown_enum"
};
constexpr Int appId = 1381184053;
const Text incidentId = "sample-incident-1";
const Text otherId = "sample-incident-2";

void check(bool ok, const Text& why) {
    if (!ok) throw std::runtime_error(why);
}

void sqlCheck(int rc, const char* operation) {
    if (rc != SQLITE_OK) throw std::runtime_error(Text(operation) + " sqlite_rc=" + std::to_string(rc));
}

Text hex(const BYTE* bytes, std::size_t count) {
    constexpr char digits[] = "0123456789abcdef";
    Text result;
    for (std::size_t i = 0; i < count; ++i) {
        result.push_back(digits[bytes[i] >> 4]);
        result.push_back(digits[bytes[i] & 15]);
    }
    return result;
}

Text digest(const Text& data) {
    check(data.size() <= std::numeric_limits<ULONG>::max(), "digest size");
    BYTE hash[32]{};
    check(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                     reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                     static_cast<ULONG>(data.size()), hash, sizeof(hash)) == 0, "SHA-256");
    return hex(hash, sizeof(hash));
}

struct Trial {
    Text name;
    Text id;
    Path dir;
    std::vector<Path> files;
    bool gap = false;
    bool incomplete = false;

    void start() {
        BYTE random[16]{};
        check(BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0, "run id");
        id = hex(random, sizeof(random));
        std::cout << "case=" << name << " run=" << id << " sqlite=" << sqlite3_libversion() << '\n';
        const auto parent = fs::canonical(fs::temp_directory_path());
        const auto candidate = parent / ("sm-" + id);
        check(candidate.is_absolute() && fs::create_directory(candidate), "exclusive temp directory");
        dir = candidate;
    }

    Path fresh(const char* label) {
        const auto file = dir / (Text(label) + ".db");
        check(file.parent_path() == dir && !fs::exists(file), "fresh path");
        files.push_back(file);
        return file;
    }

    void cleanup() const {
        if (dir.empty()) return;
        check(fs::canonical(dir) == dir && !(GetFileAttributesW(dir.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT),
              "private directory changed");
        for (const auto& file : files) {
            for (const auto suffix : {L"-wal", L"-shm", L"-journal", L""}) {
                Path item = file;
                item += suffix;
                if (!fs::exists(item)) continue;
                check(item.parent_path() == dir && fs::is_regular_file(item) &&
                      !(GetFileAttributesW(item.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) &&
                      fs::hard_link_count(item) == 1, "unexpected cleanup entry");
                check(fs::remove(item) && !fs::exists(item), "file cleanup");
            }
        }
        check(fs::is_empty(dir) && fs::remove(dir) && !fs::exists(dir), "directory cleanup");
        std::cout << "cleanup=1 empty=1 removed=1 run=" << id << '\n';
    }

    void finding(const Text& where) {
        gap = true;
        std::cout << "violation=" << where << '\n';
    }
};

struct Database {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db{nullptr, sqlite3_close_v2};

    Database(const Path& path, int mode) {
        sqlite3* raw = nullptr;
        const int opened = sqlite3_open_v2(path.u8string().c_str(), &raw, mode, nullptr);
        db.reset(raw);
        sqlCheck(opened, "open");
        check(sqlite3_db_readonly(raw, "main") == (mode == SQLITE_OPEN_READONLY ? 1 : 0), "access mode");
        sql("PRAGMA foreign_keys=ON");
        check(sql("PRAGMA foreign_keys") == Rows{{Int{1}}}, "foreign keys off");
    }

    Rows sql(const Text& query, const Row& args = {}) const {
        sqlite3_stmt* s = nullptr;
        sqlCheck(sqlite3_prepare_v2(db.get(), query.c_str(), -1, &s, nullptr), "prepare");
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(s, sqlite3_finalize);
        check(static_cast<std::size_t>(sqlite3_bind_parameter_count(s)) == args.size(), "SQL argument count");
        int index = 0;
        for (const auto& arg : args) {
            ++index;
            if (const auto* n = std::get_if<Int>(&arg)) {
                sqlCheck(sqlite3_bind_int64(s, index, *n), "bind int");
            } else if (const auto* t = std::get_if<Text>(&arg)) {
                sqlCheck(sqlite3_bind_text64(s, index, t->data(), t->size(), SQLITE_TRANSIENT, SQLITE_UTF8), "bind text");
            } else {
                check(std::holds_alternative<std::monostate>(arg), "unexpected fixture type");
                sqlCheck(sqlite3_bind_null(s, index), "bind null");
            }
        }
        Rows result;
        for (;;) {
            const int rc = sqlite3_step(s);
            if (rc == SQLITE_DONE) break;
            if (rc != SQLITE_ROW) sqlCheck(rc, "step");
            Row row;
            for (int c = 0; c < sqlite3_column_count(s); ++c) {
                const auto type = sqlite3_column_type(s, c);
                if (type == SQLITE_NULL) row.emplace_back();
                else if (type == SQLITE_INTEGER) row.emplace_back(sqlite3_column_int64(s, c));
                else if (type == SQLITE_FLOAT) row.emplace_back(sqlite3_column_double(s, c));
                else if (type == SQLITE_TEXT) {
                    const auto* data = sqlite3_column_text(s, c);
                    check(data != nullptr, "text conversion");
                    row.emplace_back(Text(reinterpret_cast<const char*>(data),
                                          static_cast<std::size_t>(sqlite3_column_bytes(s, c))));
                } else {
                    const auto* data = static_cast<const unsigned char*>(sqlite3_column_blob(s, c));
                    const auto length = sqlite3_column_bytes(s, c);
                    check(data || length == 0, "blob conversion");
                    row.emplace_back(length ? Bytes(data, data + length) : Bytes{});
                }
            }
            result.push_back(std::move(row));
        }
        sqlCheck(sqlite3_finalize(stmt.release()), "finalize");
        return result;
    }

    void close() {
        check(sqlite3_get_autocommit(db.get()) && !sqlite3_next_stmt(db.get(), nullptr), "unfinished SQL");
        sqlCheck(sqlite3_close(db.get()), "close");
        static_cast<void>(db.release());
    }
};

const Text& str(const Cell& cell) { return std::get<Text>(cell); }
Int integer(const Cell& cell) { return std::get<Int>(cell); }

// Frame each value with its storage class and length. Keep raw cells for exact comparisons too.
Text fingerprint(const Tables& tables) {
    Text buffer;
    auto append = [&](const Text& value) { buffer += std::to_string(value.size()) + "#" + value; };
    for (const auto& [name, rows] : tables) {
        append(name);
        append(std::to_string(rows.size()));
        for (const auto& row : rows) {
            append(std::to_string(row.size()));
            for (const auto& v : row) {
                append(std::to_string(v.index()));
                if (const auto* value = std::get_if<Text>(&v)) append(*value);
                if (const auto* n = std::get_if<Int>(&v)) append(std::to_string(*n));
                if (const auto* bytes = std::get_if<Bytes>(&v)) append(hex(bytes->data(), bytes->size()));
                if (const auto* d = std::get_if<double>(&v)) append(Text(reinterpret_cast<const char*>(d), sizeof(*d)));
            }
        }
    }
    return digest(buffer);
}

Tables inspect(const Database& db) {
    Tables data;
    for (const auto* pragma : {"application_id", "user_version", "journal_mode", "quick_check",
                               "integrity_check", "foreign_key_check"}) {
        data[pragma] = db.sql(Text("PRAGMA ") + pragma);
    }
    data["sqlite_schema"] = db.sql("SELECT rowid,* FROM sqlite_schema ORDER BY rowid");
    for (const auto& table : db.sql("SELECT name FROM sqlite_schema WHERE type='table' ORDER BY name")) {
        const auto& name = str(table.at(0));
        check(!name.empty() && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz_0123456789") == Text::npos &&
              !data.count(name), "unexpected table name");
        data[name] = db.sql("SELECT * FROM \"" + name + "\" ORDER BY rowid");
    }
    return data;
}

void verifyHeader(const Tables& data, Int version) {
    check(data.at("application_id") == Rows{{appId}} && data.at("user_version") == Rows{{version}} &&
          data.at("journal_mode") == Rows{{Text("wal")}}, "database identity");
    check(data.at("quick_check") == Rows{{Text("ok")}} && data.at("integrity_check") == Rows{{Text("ok")}} &&
          data.at("foreign_key_check").empty(), "SQLite integrity or foreign keys");
}

struct Snapshot {
    Tables data;
    Text logical;
    Text mainHash;
    Text fileId;
};

Snapshot snapshot(const Path& path, const char* phase) {
    Database reader(path, SQLITE_OPEN_READONLY);
    Snapshot s;
    s.data = inspect(reader);
    reader.close();
    s.logical = fingerprint(s.data);

    // Hash the closed main file. Transient shared memory and empty WALs are separate evidence.
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(handle != INVALID_HANDLE_VALUE, "read closed main file");
    std::unique_ptr<void, decltype(&CloseHandle)> owner(handle, CloseHandle);
    BY_HANDLE_FILE_INFORMATION info{};
    check(GetFileInformationByHandle(handle, &info) && info.nFileSizeHigh == 0 && info.nFileSizeLow > 0,
          "file identity");
    s.fileId = std::to_string(info.dwVolumeSerialNumber) + "-" + std::to_string(info.nFileIndexHigh) +
               "-" + std::to_string(info.nFileIndexLow);
    Text content(info.nFileSizeLow, '\0');
    DWORD received = 0;
    check(ReadFile(handle, content.data(), info.nFileSizeLow, &received, nullptr) && received == info.nFileSizeLow,
          "read main bytes");
    owner.reset();
    s.mainHash = digest(content);
    const Path wal(path.wstring() + L"-wal");
    const Path shm(path.wstring() + L"-shm");
    std::cout << "snapshot=" << phase << " file=" << path.filename().u8string()
              << " readonly=1 file_id=" << s.fileId << " main_sha256=" << s.mainHash
              << " typed_sha256=" << s.logical << " wal_exists=" << fs::exists(wal)
              << " wal_bytes=" << (fs::exists(wal) ? fs::file_size(wal) : 0)
              << " shm_exists=" << fs::exists(shm) << '\n';
    std::cout << "application_id=" << integer(s.data.at("application_id").at(0).at(0))
              << " user_version=" << integer(s.data.at("user_version").at(0).at(0))
              << " journal=" << str(s.data.at("journal_mode").at(0).at(0))
              << " quick_check=" << str(s.data.at("quick_check").at(0).at(0))
              << " integrity_check=" << str(s.data.at("integrity_check").at(0).at(0))
              << " foreign_key_rows=" << s.data.at("foreign_key_check").size() << '\n';
    for (const auto& [table, rows] : s.data) {
        if (table != "quick_check" && table != "integrity_check" && table != "foreign_key_check")
            std::cout << table << '=' << rows.size() << ' ';
    }
    std::cout << '\n';
    if (s.data.count("record_history")) {
        for (const auto& row : s.data.at("record_history")) {
            const auto& json = str(row.at(3));
            std::cout << "history_id=" << str(row.at(0)) << " version=" << integer(row.at(1))
                      << " committed_ms=" << integer(row.at(2)) << " utf8_bytes=" << json.size()
                      << " json_sha256=" << digest(json) << '\n';
        }
        for (const auto& row : s.data.at("accepted_events"))
            std::cout << "event=" << str(row.at(0)) << " accepted_ms=" << integer(row.at(3))
                      << " original_digest=" << str(row.at(2)) << '\n';
    }
    return s;
}

bool unchanged(Trial& trial, const Snapshot& before, const Snapshot& after) {
    bool equal = before.data == after.data && before.logical == after.logical;
    std::cout << "compare typed_rows_and_schema_equal=" << equal
              << " main_bytes_equal=" << (before.mainHash == after.mainHash)
              << " file_identity_equal=" << (before.fileId == after.fileId) << '\n';
    if (!equal) {
        for (const auto& [name, expected] : before.data) {
            if (!after.data.count(name)) { std::cout << "missing=" << name << '\n'; continue; }
            const auto& actual = after.data.at(name);
            if (expected == actual) continue;
            std::cout << "changed=" << name << " rows_before=" << expected.size() << " rows_after=" << actual.size();
            for (std::size_t r = 0; r < std::min(expected.size(), actual.size()); ++r) {
                if (expected[r] == actual[r]) continue;
                std::cout << " row=" << r;
                for (std::size_t c = 0; c < std::min(expected[r].size(), actual[r].size()); ++c)
                    if (expected[r][c] != actual[r][c]) std::cout << " column=" << c;
            }
            std::cout << '\n';
        }
        for (const auto& pair : after.data)
            if (!before.data.count(pair.first)) std::cout << "added=" << pair.first << '\n';
    }
    if (!equal || before.mainHash != after.mainHash || before.fileId != after.fileId) {
        trial.finding("database_changed");
        return false;
    }
    return true;
}

SqliteConfiguration config(const Path& path, SqliteOpenMode mode = SqliteOpenMode::OpenExisting) {
    check(path.is_absolute(), "absolute path");
    return {path.u8string(), std::chrono::milliseconds{0}, mode};
}

// Observe only the single OpenExisting connection. No callback modifies SQL, the journal or its return codes.
struct Monitor {
    inline static Monitor* pending = nullptr;
    Path path;
    int connections = 0, closes = 0, identityChecks = 0, fkChecks = 0;
    int writes = 0, begins = 0, rollbacks = 0, dml = 0;
    Int changes = 0;
    bool invalid = false;
    int closeCode = SQLITE_OK;

    static int trace(unsigned event, void* context, void* object, void* detail) noexcept {
        auto& m = *static_cast<Monitor*>(context);
        if (event == SQLITE_TRACE_CLOSE) {
            auto* db = static_cast<sqlite3*>(object);
            m.closeCode = sqlite3_errcode(db);
            m.changes = sqlite3_total_changes64(db);
            ++m.closes;
        } else if (event == SQLITE_TRACE_STMT && detail) {
            const std::string_view sql(static_cast<const char*>(detail));
            if (sql.find("pragma_application_id") != sql.npos) ++m.identityChecks;
            if (sql == "PRAGMA foreign_key_check") ++m.fkChecks;
            if (sql == "BEGIN IMMEDIATE") ++m.begins;
            if (sql == "ROLLBACK") ++m.rollbacks;
            if (sql.find("INSERT ") == 0 || sql.find("UPDATE ") == 0 || sql.find("DELETE ") == 0) ++m.dml;
        }
        return 0;
    }

    static int watch(sqlite3* db, char**, const sqlite3_api_routines*) noexcept {
        auto* m = pending;
        if (!m) return SQLITE_OK;
        const char* filename = sqlite3_db_filename(db, "main");
        if (!filename || !*filename) return SQLITE_OK;
        try {
            if (fs::u8path(filename).lexically_normal() != m->path.lexically_normal()) return SQLITE_OK;
            ++m->connections;
            if (sqlite3_db_readonly(db, "main") != 0 ||
                sqlite3_trace_v2(db, SQLITE_TRACE_STMT | SQLITE_TRACE_CLOSE, trace, m) != SQLITE_OK)
                m->invalid = true;
            sqlite3_update_hook(db, [](void* p, int, const char*, const char*, sqlite3_int64) {
                ++static_cast<Monitor*>(p)->writes;
            }, m);
        } catch (...) { m->invalid = true; }
        return SQLITE_OK;
    }

    explicit Monitor(const Path& file) : path(file) {}
    static auto callback() { return reinterpret_cast<void(*)()>(watch); }

    std::unique_ptr<Store> open() {
        check(!pending, "monitor already active");
        sqlCheck(sqlite3_auto_extension(callback()), "install monitor");
        pending = this;
        std::unique_ptr<Store> store;
        try {
            store = std::make_unique<Store>(config(path));
            std::cout << "OpenExisting opened=1" << std::endl;
        } catch (const std::runtime_error& e) {
            std::cout << "OpenExisting opened=0 constructor_error=" << e.what() << '\n';
            if (Text(e.what()) != "Cannot initialize or validate isolated incident storage") throw;
        }
        check(sqlite3_cancel_auto_extension(callback()) == 1, "monitor cancellation");
        pending = nullptr;
        return store;
    }

    ~Monitor() {
        if (pending == this) {
            pending = nullptr;
            sqlite3_cancel_auto_extension(callback());
        }
    }

    void review(Trial& trial, bool save) const {
        std::cout << "observer connections=" << connections << " closed=" << closes << " close_code=" << closeCode
                  << " gate=" << identityChecks << " fk_checks=" << fkChecks << " begin_immediate=" << begins
                  << " rollback=" << rollbacks << " dml=" << dml << " update_hook=" << writes
                  << " total_changes=" << changes << '\n';
        check(!invalid && connections == 1 && closes == 1 && identityChecks == 1, "incomplete observation");
        check(closeCode != SQLITE_BUSY && closeCode != SQLITE_LOCKED, "locked observer");
        if (writes || changes || dml) trial.finding("unexpected_write");
        if (begins > (save ? 1 : 0)) trial.finding("extra_write_transaction");
        if (save && !writes && !changes && !dml)
            check(begins == 1 && rollbacks == 1, "missing save transaction evidence");
    }
};

Records examples() {
    Records records;
    for (Version n = 1; n <= 3; ++n) {
        IncidentRecord r = records.empty() ? IncidentRecord{} : records.back();
        r.recordVersion = n;
        r.incident.id = incidentId;
        r.incident.revision = n;
        r.incident.kind = IncidentKind::Unknown;
        r.incident.status = IncidentStatus::Detected;
        r.incident.detectedAt = UtcTime{std::chrono::milliseconds{1700000000000LL}};
        const auto at = r.incident.detectedAt + std::chrono::milliseconds{static_cast<Int>(n - 1)};
        const Text suffix = std::to_string(n);
        r.incident.evidence.push_back(Evidence{"observation-" + suffix, at, EvidenceKind::Failure,
            Error{ErrorCode::InternalError, "synthetic-detail-" + suffix}});
        r.acceptedEventIds.push_back("event-" + suffix);
        records.push_back(std::move(r));
    }
    return records;
}

template<class T>
T control(Result<T> result, const char* api) {
    if (const auto* error = std::get_if<Error>(&result)) {
        std::cout << "control_api=" << api << " code=" << static_cast<int>(error->code)
                  << " reason=" << error->sanitizedMessage << '\n';
        throw std::runtime_error("control rejected");
    }
    return std::get<T>(std::move(result));
}

SaveReceipt append(Store& store, const IncidentRecord& record) {
    auto receipt = control(store.save(record, record.recordVersion - 1), "save");
    check(receipt.incidentId == incidentId && receipt.recordVersion == record.recordVersion &&
          receipt.committedAt.time_since_epoch().count() > 0, "control receipt");
    std::cout << "control_api=save receipt=1 version=" << receipt.recordVersion
              << " committed_ms=" << receipt.committedAt.time_since_epoch().count() << '\n';
    return receipt;
}

void readControl(const Path& path, const Records& records, std::size_t count) {
    Store store(config(path));
    const auto expected = codec::Encode(records.at(count - 1));
    check(codec::Encode(control(store.load(incidentId), "load")) == expected, "control load mismatch");
    const auto pending = control(store.loadPending(), "loadPending");
    check(pending.size() == 1 && codec::Encode(pending.front()) == expected, "control pending mismatch");
    auto page = control(store.history(0, 10), "history");
    check(page.size() == count, "control page size");
    std::sort(page.begin(), page.end(), [](const auto& a, const auto& b) {return a.recordVersion < b.recordVersion;});
    for (std::size_t i = 0; i < count; ++i)
        check(codec::Encode(page[i]) == codec::Encode(records.at(i)), "control history mismatch");
    std::cout << "control=" << path.filename().u8string() << " opened=1 load=match loadPending=match history="
              << count << " full_records=match\n";
}

void verifyLedger(const Snapshot& s, const Path& path, const Records& records, const Receipts& receipts) {
    const auto& data = s.data;
    verifyHeader(data, 1);
    const Int count = static_cast<Int>(receipts.size());
    check(data.size() == 20 && data.at("incidents") == Rows{{incidentId, path.u8string(), count, count,
          Text("Detected"), Text("Unknown"), Int{1700000000000LL}, std::monostate{}, Int{0}}}, "incident row");
    for (const auto* name : {"approvals", "plans", "plan_evidence", "rule_audits", "attempts", "dispatch_claims",
                             "execution_observations", "verification_batches", "prepared_attempt_terminations"})
        check(data.at(name).empty(), Text("unexpected control rows in ") + name);
    Rows history, events, evidence;
    Database reader(path, SQLITE_OPEN_READONLY);
    for (std::size_t i = 0; i < receipts.size(); ++i) {
        const auto& r = records.at(i);
        const auto& e = r.incident.evidence.back();
        const Text json = codec::Encode(r);
        const auto at = receipts[i].committedAt.time_since_epoch().count();
        history.push_back({incidentId, static_cast<Int>(r.recordVersion), at, json});
        events.push_back({r.acceptedEventIds.back(), incidentId, "record-sha256:" + digest(json), at});
        const auto fragment = reader.sql("SELECT json_extract(?1,'$.incident.evidence[#-1]')", {json});
        evidence.push_back({incidentId, e.id, e.observedAt.time_since_epoch().count(), Text("Failure"),
                            fragment.at(0).at(0)});
    }
    reader.close();
    check(data.at("record_history") == history && data.at("accepted_events") == events &&
          data.at("evidence") == evidence, "control timestamps, bytes, events or evidence");
    std::cout << "control_sql versions=" << count << " receipts=match event_hashes=match typed_tables=13\n";
}

Snapshot seed(const Path& path, const Records& records, Receipts& receipts, std::size_t count) {
    {
        Store store(config(path, SqliteOpenMode::InitializeNew));
        for (std::size_t i = 0; i < count; ++i) receipts.push_back(append(store, records.at(i)));
    }
    readControl(path, records, count);
    auto state = snapshot(path, "seed");
    verifyLedger(state, path, records, receipts);
    return state;
}

void advanceControl(const Path& path, const Records& records, Receipts receipts) {
    readControl(path, records, 2);
    {
        Store store(config(path));
        receipts.push_back(append(store, records.at(2)));
    }
    readControl(path, records, 3);
    verifyLedger(snapshot(path, "advanced"), path, records, receipts);
    std::cout << "control_2_to_3=pass candidate_sha256=" << digest(codec::Encode(records.at(2))) << '\n';
}

void writable(const Path& path, int expectedGate) {
    Database writer(path, SQLITE_OPEN_READWRITE);
    writer.sql("BEGIN IMMEDIATE");
    const auto gate = writer.sql("SELECT count(*) FROM pragma_application_id,pragma_user_version,"
        "pragma_journal_mode,pragma_foreign_keys WHERE application_id=1381184053 AND user_version=1 "
        "AND journal_mode='wal' AND foreign_keys=1");
    writer.sql("ROLLBACK");
    writer.close();
    check(gate == Rows{{static_cast<Int>(expectedGate)}}, "unexpected identity gate");
    std::cout << "access=readwrite lock_probe=ok identity_gate=" << expectedGate << '\n';
}

void verifyUnrelated(const Tables& tables) {
    verifyHeader(tables, 1);
    check(tables.size() == 8 && tables.at("sqlite_schema").size() == 1 &&
          tables.at("unrelated") == Rows{{Int{41}, Text("isolated-sentinel")}}, "unrelated fixture");
}

void unrelated(const Path& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(file != INVALID_HANDLE_VALUE && CloseHandle(file), "reserve unrelated file");
    Database db(path, SQLITE_OPEN_READWRITE);
    check(db.sql("PRAGMA journal_mode=WAL") == Rows{{Text("wal")}}, "enable WAL");
    db.sql("PRAGMA application_id=1381184053");
    db.sql("PRAGMA user_version=1");
    db.sql("CREATE TABLE unrelated(id INTEGER PRIMARY KEY, label TEXT NOT NULL)");
    db.sql("INSERT INTO unrelated VALUES(41,'isolated-sentinel')");
    verifyUnrelated(inspect(db));
    db.close();
}

void schemaCase(Trial& trial, const Records& records) {
    Receipts controlReceipts;
    seed(trial.fresh("control"), records, controlReceipts, 1);
    const auto file = trial.fresh("schema");
    const bool newer = trial.name == "newer_schema";
    Tables expected;
    if (newer) {
        Receipts receipts;
        expected = seed(file, records, receipts, 1).data;
        Database db(file, SQLITE_OPEN_READWRITE);
        db.sql("PRAGMA user_version=2");
        db.close();
        expected.at("user_version") = Rows{{Int{2}}};
        std::cout << "mutation=user_version 1->2\n";
    } else {
        unrelated(file);
        std::cout << "fixture=unrelated_only sentinel=41 label=isolated-sentinel incident_tables=0\n";
    }
    writable(file, newer ? 0 : 1);
    const auto before = snapshot(file, "before_open");
    if (newer) {
        verifyHeader(before.data, 2);
        check(before.data == expected, "more than user_version changed");
    } else verifyUnrelated(before.data);

    std::cout << "expected=reject_at_constructor\n";
    Monitor watch(file);
    auto store = watch.open();
    const bool opened = static_cast<bool>(store);
    if (opened) {
        trial.finding("OpenExisting_accepted_schema");
        if (!newer) {
            const auto pending = store->loadPending();
            if (const auto* error = std::get_if<Error>(&pending)) {
                std::cout << "diagnostic=loadPending accepted=0 code=" << static_cast<int>(error->code)
                          << " reason=" << error->sanitizedMessage << '\n';
                if (error->code == ErrorCode::Busy) trial.incomplete = true;
            } else std::cout << "diagnostic=loadPending accepted=1 count=" << std::get<Records>(pending).size() << '\n';
        }
    }
    store.reset();
    const auto after = snapshot(file, "after_open");
    const bool preserved = unchanged(trial, before, after);
    watch.review(trial, false);
    if (preserved && !watch.writes && !watch.changes && !watch.dml) {
        if (!newer) verifyUnrelated(after.data);
        writable(file, newer ? 0 : 1);
    }
    if (!opened) {
        check(watch.closeCode == SQLITE_OK && (newer ? watch.fkChecks == 0 : watch.fkChecks == 1),
              "constructor refusal not isolated to schema");
    }
    std::cout << "schema expected_opened=0 actual_opened=" << opened << " preserved=" << preserved << '\n';
}

Text mutation(const Text& name, const IncidentRecord& second) {
    const Text original = codec::Encode(second);
    Text result = original;
    if (name == "truncated_json") {
        check(result.back() == '}', "final object delimiter");
        result.pop_back();
    } else if (name == "oversized_json") {
        static_assert(codec::kMaxRecordBytes == 1048576);
        auto boundary = second;
        auto& detail = std::get<Error>(boundary.incident.evidence.back().observation).sanitizedMessage;
        check(original.size() < codec::kMaxRecordBytes, "oversize seed");
        detail.append(codec::kMaxRecordBytes - original.size(), 'x');
        result = codec::Encode(boundary);
        check(result.size() == codec::kMaxRecordBytes && codec::Encode(codec::Decode(result)) == result,
              "codec at inclusive boundary");
        std::cout << "codec_boundary_bytes=" << result.size() << " roundtrip=1 field=sanitizedMessage\n";
        const auto pos = result.find(detail);
        check(pos != Text::npos && result.at(pos + detail.size()) == '"', "padding position");
        result.insert(pos + detail.size(), 1, 'x');
        check(result.size() == codec::kMaxRecordBytes + 1, "one byte over");
    } else if (name == "id_mismatch") {
        auto alternate = second;
        alternate.incident.id = otherId;
        result = codec::Encode(alternate);
    } else {
        check(name == "unknown_enum", "unknown case");
        const Text status = "\"status\":\"Detected\"";
        const auto pos = result.find(status);
        check(pos != Text::npos && pos == result.rfind(status), "unique incident status");
        result.replace(pos, status.size(), "\"status\":\"UndefinedStatus\"");
    }
    check(result != original, "unchanged sample");
    std::cout << "mutation=" << name << " history_version=2 original_bytes=" << original.size()
              << " actual_bytes=" << result.size() << " original_sha256=" << digest(original)
              << " actual_sha256=" << digest(result) << '\n';
    return result;
}

void diagnose(const Path& file, const Text& name, const Text& json) {
    Database db(file, SQLITE_OPEN_READONLY);
    const auto facts = db.sql("SELECT json_valid(canonical_record_json),length(CAST(canonical_record_json AS BLOB)),"
                              "typeof(canonical_record_json), incident_id FROM record_history WHERE record_version=2");
    const bool valid = name != "truncated_json";
    check(facts == Rows{{Int{valid ? 1 : 0}, static_cast<Int>(json.size()), Text("text"), incidentId}},
          "stored JSON syntax, length or relational key");
    if (valid) {
        const auto fields = db.sql("SELECT json_extract(canonical_record_json,'$.incident.id'),"
            "json_extract(canonical_record_json,'$.incident.status'),json_extract(canonical_record_json,'$.recordVersion') "
            "FROM record_history WHERE record_version=2");
        check(fields == Rows{{name == "id_mismatch" ? otherId : incidentId,
              Text(name == "unknown_enum" ? "UndefinedStatus" : "Detected"), Int{2}}}, "JSON fields");
        codec::ValidateJsonParserInput(json);
        std::cout << "stored_id=" << incidentId << " json_id=" << str(fields[0][0])
                  << " relational_status=Detected json_status=" << str(fields[0][1]) << '\n';
    }
    db.close();
    std::cout << "json_valid=" << valid << " sql_bytes=" << json.size() << " direct_codec=";
    Text reason;
    std::optional<IncidentRecord> decoded;
    try {
        decoded = codec::Decode(json);
    } catch (const std::runtime_error& error) {
        reason = error.what();
    }
    if (decoded) {
        std::cout << "accepted id=" << decoded->incident.id << '\n';
        check(name == "id_mismatch" && decoded->incident.id == otherId && codec::Encode(*decoded) == json,
              "unexpected direct codec result");
    } else {
        std::cout << "rejected reason=" << reason << '\n';
        check((name == "truncated_json" && reason.find("at byte") != Text::npos) ||
              (name == "oversized_json" && reason == "IncidentRecord input exceeds byte limit") ||
              (name == "unknown_enum" && reason == "unknown case-sensitive enum value"), "unexplained codec refusal");
    }
}

// Start with an empty real schema. Only the target path and, for fault trials,
// one bound TEXT cell differ from the immutable reference. Keep both event hashes.
Snapshot prepare(const Path& file, const Snapshot& reference, const Text& json) {
    { Store empty(config(file, SqliteOpenMode::InitializeNew)); }
    Tables expected = reference.data;
    expected.at("incidents").at(0).at(1) = file.u8string();
    expected.at("record_history").at(1).at(3) = json;
    Database db(file, SQLITE_OPEN_READWRITE);
    db.sql("BEGIN IMMEDIATE");
    for (const auto* table : {"incidents", "evidence", "accepted_events", "record_history"}) {
        for (const auto& row : expected.at(table)) {
            Text insert = Text("INSERT INTO ") + table + " VALUES(";
            for (std::size_t i = 0; i < row.size(); ++i) insert += i ? ",?" : "?";
            db.sql(insert + ")", row);
            check(sqlite3_changes(db.db.get()) == 1, "fixture insert");
        }
    }
    db.sql("COMMIT");
    db.close();
    writable(file, 1);
    auto before = snapshot(file, "inserted");
    check(before.data == expected, "fixture differs beyond the specified path or JSON");
    verifyHeader(before.data, 1);
    std::cout << "fixture_verified=1 target_key=local timestamps=preserved event_digests=original"
                 " history_v1=exact only_v2_json_differs="
              << (json != str(reference.data.at("record_history").at(1).at(3))) << '\n';
    return before;
}

Text codeName(ErrorCode code) {
    switch (code) {
    case ErrorCode::Conflict: return "Conflict";
    case ErrorCode::StorageUnavailable: return "StorageUnavailable";
    case ErrorCode::Busy: return "Busy";
    case ErrorCode::Stale: return "Stale";
    case ErrorCode::OutcomeUncertain: return "OutcomeUncertain";
    case ErrorCode::NotFound: return "NotFound";
    default: return "other";
    }
}

void describe(const IncidentRecord& record) {
    std::cout << " returned_id=" << record.incident.id << " version=" << record.recordVersion
              << " status=" << static_cast<int>(record.incident.status);
}
void describe(const Records& records) {
    std::cout << " count=" << records.size();
    for (const auto& r : records) describe(r);
}
void describe(const SaveReceipt& receipt) {
    std::cout << " receipt=1 id=" << receipt.incidentId << " version=" << receipt.recordVersion;
}

template<class T>
void evaluate(Trial& trial, const Text& api, const Result<T>& result) {
    std::cout << "api=" << api << " expected=reject";
    if (const auto* value = std::get_if<T>(&result)) {
        std::cout << " accepted=1";
        describe(*value);
        std::cout << '\n';
        trial.finding(api + "_accepted");
        return;
    }
    const auto& error = std::get<Error>(result);
    const auto& message = error.sanitizedMessage;
    std::cout << " accepted=0 code=" << codeName(error.code) << '(' << static_cast<int>(error.code)
              << ") reason=" << message;
    if (api == "save") std::cout << " receipt=0";
    std::cout << '\n';
    // Do not count unrelated failures, a stale version or a busy database as a content rejection.
    const bool history = api == "history";
    const bool storage = error.code == ErrorCode::StorageUnavailable;
    const bool conflict = error.code == ErrorCode::Conflict;
    const bool codecFailure = storage && message == "Cannot validate incident storage or codec";
    const bool explained =
        (trial.name == "truncated_json" && (history ? codecFailure :
            storage && message == "SQLite incident operation failed (1)")) ||
        (trial.name == "unknown_enum" && (history ? codecFailure :
            storage && message == "Incident and history disagree")) ||
        (trial.name == "oversized_json" && conflict && message == "Invalid SQLite text") ||
        (trial.name == "id_mismatch" && conflict && message == "Snapshot identity or encoding mismatch");
    if (!explained) {
        std::cout << "unexplained_refusal=" << api << '\n';
        trial.incomplete = true;
    }
}

void exercise(Trial& trial, const Path& file, const Snapshot& before, const IncidentRecord& candidate, bool save) {
    std::cout << "trial=" << (save ? "isolated_save" : "reads") << " version=2\n";
    Monitor monitor(file);
    auto store = monitor.open();
    const bool opened = static_cast<bool>(store);
    if (!opened) {
        std::cout << "interfaces=not_called content_cause=unproven\n";
        trial.incomplete = true;
    } else if (save) {
        std::cout << "expectedRecordVersion=2 candidate_version=3 attempts=1 candidate_sha256="
                  << digest(codec::Encode(candidate)) << '\n';
        evaluate(trial, "save", store->save(candidate, 2));
    } else {
        evaluate(trial, "load", store->load(incidentId));
        evaluate(trial, "loadPending", store->loadPending());
        evaluate(trial, "history", store->history(0, 10));
    }
    store.reset();
    const auto after = snapshot(file, save ? "after_save" : "after_reads");
    if (unchanged(trial, before, after)) {
        verifyHeader(after.data, 1);
        std::cout << "history_v1=preserved history_v2=preserved version3=absent events=unchanged"
                     " approvals=0 attempts=0 claims=0 executions=0\n";
    }
    monitor.review(trial, save && opened);
}

void metadataCase(Trial& trial, const Records& records) {
    const Path source = trial.fresh("reference");
    Receipts receipts;
    const auto reference = seed(source, records, receipts, 2);
    advanceControl(source, records, receipts);

    const Path clean = trial.fresh("insert-control");
    const auto clone = prepare(clean, reference, codec::Encode(records.at(1)));
    verifyLedger(clone, clean, records, receipts);
    advanceControl(clean, records, receipts);

    const Text changed = mutation(trial.name, records.at(1));
    for (const bool save : {false, true}) {
        const auto path = trial.fresh(save ? "save" : "read");
        const auto before = prepare(path, reference, changed);
        diagnose(path, trial.name, str(before.data.at("record_history").at(1).at(3)));
        exercise(trial, path, before, records.at(2), save);
    }
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3 || std::string_view(argv[1]) != "--case") return 2;
    const std::string_view name(argv[2]);
    if (std::find(std::begin(cases), std::end(cases), name) == std::end(cases)) return 2;
    Trial trial;
    trial.name = Text(name);
    try {
        trial.start();
        const auto records = examples();
        if (name == "newer_schema" || name == "unrelated_schema") schemaCase(trial, records);
        else metadataCase(trial, records);
    } catch (const std::exception& e) {
        trial.incomplete = true;
        std::cerr << "test_error=" << e.what() << " run=" << trial.id << '\n';
    } catch (...) {
        trial.incomplete = true;
        std::cerr << "unexpected exception run=" << trial.id << '\n';
    }
    try {
        trial.cleanup();
    } catch (const std::exception& e) {
        trial.incomplete = true;
        std::cerr << "cleanup_error=" << e.what() << " run=" << trial.id << '\n';
    }
    const int exitCode = trial.incomplete ? 1 : (trial.gap ? 3 : 0);
    std::cout << (trial.incomplete ? "SM_ERROR" : (trial.gap ? "SM_GAP" : "SM_PASS"))
              << " case=" << name << '\n';
    return exitCode;
}
