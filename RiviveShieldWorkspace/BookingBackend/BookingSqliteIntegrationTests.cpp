#include "p3_draft.hpp"
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;
using namespace rivive::p3_draft;
using namespace std::chrono_literals;
using Json = nlohmann::json;

namespace {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct TempDatabase {
    fs::path root = fs::temp_directory_path() / ("rs08-rs24-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    TempDatabase() { check(fs::create_directory(root), "Cannot create test directory"); }
    ~TempDatabase() {
        std::error_code ec;
        for (const auto* name : {"booking.db", "booking.db-wal", "booking.db-shm", "booking.db-journal"})
            fs::remove(root / name, ec);
        fs::remove(root, ec);
    }
    std::string path() const { return (root / "booking.db").u8string(); }
};

struct SqliteHandle {
    sqlite3* db = nullptr;
    ~SqliteHandle() { if (db) sqlite3_close(db); }
    void open(const std::string& path, int mode) {
        check(sqlite3_open_v2(path.c_str(), &db, mode, nullptr) == SQLITE_OK,
            "Cannot open test database");
    }
};

class FailFirstReply final : public BookingRepository {
public:
    explicit FailFirstReply(SqliteBookingRepository& repository) : storage(repository) {}
    Result<std::vector<Room>> listRooms() const override { return storage.listRooms(); }
    Result<BookingSnapshot> snapshot() const override { return storage.snapshot(); }
    Result<BookingCreateResult> createIfAvailable(const BookingRequest& req, UtcTime now) override {
        auto result = storage.createIfAvailable(req, now);
        if (auto* saved = std::get_if<BookingCreateResult>(&result); saved && saved->created)
            saved->booking.syntheticLabel = std::string(1, static_cast<char>(0xFF));
        return result;
    }
private:
    SqliteBookingRepository& storage;
};

constexpr int port = 18082;

class LocalServer {
public:
    explicit LocalServer(BookingService& service)
        : server(service, {"127.0.0.1", port, "", 8192, 1500ms}),
          worker([this] { status = server.run(); }) {}
    ~LocalServer() { stop(); }
    void stop() {
        if (worker.joinable()) {
            server.requestStop();
            worker.join();
        }
    }
    Status status = std::monostate{};
private:
    BookingHttpServer server;
    std::thread worker;
};

struct Reply {
    int status;
    Json body;
};

Reply postBooking(BookingRepository& repo, UtcTime now, const std::string& body) {
    BookingService service(repo, [now] { return now; });
    LocalServer server(service);
    httplib::Client client("127.0.0.1", port);
    client.set_connection_timeout(0, 250000);
    client.set_read_timeout(2, 0);
    bool ready = false;
    for (int n = 0; n < 30; ++n) {
        if (auto response = client.Get("/api/rooms"); response && response->status == 200) {
            ready = true;
            break;
        }
        std::this_thread::sleep_for(50ms);
    }
    check(ready, "Booking server not ready on loopback port 18082");
    auto response = client.Post("/api/bookings", body, "application/json");
    check(static_cast<bool>(response), "POST did not return a response");
    auto result = Reply{response->status, Json::parse(response->body)};
    server.stop();
    check(std::holds_alternative<std::monostate>(server.status), "HTTP server failed");
    return result;
}
}

int main() {
    try {
        TempDatabase test;
        const auto path = test.path();
        const std::string request = R"({
            "requestId":"rs08-rs24-replay","roomId":"room-01",
            "startsAt":"2026-11-26T09:00:00.000Z",
            "endsAt":"2026-11-26T10:00:00.000Z","label":"Integration booking"
        })";

        const UtcTime firstTime{123ms};
        std::string savedId;
        {
            SqliteBookingRepository store({path, 2000ms, SqliteOpenMode::InitializeNew});
            {
                SqliteHandle seed;
                seed.open(path, SQLITE_OPEN_READWRITE);
                check(sqlite3_exec(seed.db, "INSERT INTO rooms(id,name) VALUES('room-01','Room 1');",
                    nullptr, nullptr, nullptr) == SQLITE_OK, "Room seed failed");
            }
            FailFirstReply fault(store);
            const auto reply = postBooking(fault, firstTime, request);
            check(reply.status == 500 && !reply.body.contains("booking") &&
                reply.body.at("error").at("code") == "RESPONSE_SERIALIZATION_FAILED",
                "Expected serialization failure after save");
            const auto saved = store.snapshot();
            const auto& rows = std::get<BookingSnapshot>(saved).bookings;
            check(rows.size() == 1 && rows.front().createdAt == firstTime &&
                rows.front().syntheticLabel == "Integration booking", "Saved row missing or changed");
            savedId = rows.front().id;
        }

        {
            SqliteBookingRepository reopened({path, 2000ms, SqliteOpenMode::OpenExisting});
            const auto reply = postBooking(reopened, UtcTime{987ms}, request);
            check(reply.status == 200, "Expected HTTP 200 for identical replay");
            const auto& booking = reply.body.at("booking");
            check(booking.at("id") == savedId && booking.at("createdAt") == "1970-01-01T00:00:00.123Z" &&
                booking.at("label") == "Integration booking", "Replay returned a different booking");
        }
        SqliteHandle readback;
        readback.open(path, SQLITE_OPEN_READONLY);
        sqlite3_stmt* raw = nullptr;
        const int rc = sqlite3_prepare_v2(readback.db, "SELECT COUNT(*) FROM bookings;", -1, &raw, nullptr);
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(raw, sqlite3_finalize);
        check(rc == SQLITE_OK && sqlite3_step(statement.get()) == SQLITE_ROW &&
            sqlite3_column_int(statement.get(), 0) == 1, "SQLite should contain exactly one booking");
        std::cout << "RS08/RS24 SQLite restart and replay: PASS\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}