#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <iphlpapi.h>
#include "p3_draft.hpp"
#include <sqlite3.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <iostream>
#include <exception>
#include <chrono>
#include <string>
#include <stdexcept>
#include <system_error>
#include <memory>
#include <vector>
#include <cstddef>
#include <cstring>
#include <string_view>
#include <optional>
#include <algorithm>

namespace fs = std::filesystem;
using namespace rivive::p3_draft;
using namespace std::chrono_literals;

int wmain(int argc, wchar_t* argv[])
{
    static_assert(sizeof(void*) == 8, "RS09 requires x64");

    fs::path root;
    bool ownsDirectory = false;
    bool ownsDatabaseFiles = false;
    PROCESS_INFORMATION child{};
    HANDLE job = nullptr;
    bool processCleanupOk = true;
    bool readinessConfirmed = false;
    bool winsockStarted = false;
    bool socketCleanupOk = true;
    bool aliveBeforeCleanup = false;
    struct RequestResult {
        bool started = false;
        bool sent = false;
        bool fullySent = false;
        bool framedBytesReceived = false;
        bool complete = false;
        bool contentLengthVerified = false;
        bool trusted = false;
        bool jsonMatches = false;
        bool passed = false;
        int status = 0;
        std::size_t bytes = 0;
        double elapsedMs = 0;
        std::string reason = "readiness not confirmed";
    };
    RequestResult roomsReply, bookingsReply;
    RequestResult http500Reply, roomsAfter500Reply;
    bool http500AliveBefore = false;
    bool http500AliveAfter = false;
    bool http500UnexpectedExit = false;
    bool http500AliveAtCleanup = false;
    bool http500CleanupExitCodeVerified = false;
    bool http500DatabaseVerified = false;
    bool http500DatabaseMismatch = false;
    std::optional<Booking> http500SeededBooking;
    bool relayInitialDbVerified = false;
    bool relayEvidence = false;
    bool relayKnownFailure = false;
    bool relayAliveAtCleanup = false;
    bool relayCleanupExitCodeVerified = false;
    bool relayDbVerified = false;

    const char* databaseFiles[] = {
        "booking.db",
        "booking.db-wal",
        "booking.db-shm",
        "booking.db-journal"
    };

    const bool ownedProcessExit =
        argc == 3 && std::wstring_view(argv[2]) == L"--owned-process-exit";
    const bool completeHttp500 =
        argc == 3 && std::wstring_view(argv[2]) == L"--complete-http-500";
    const bool segmentedComplete =
        argc == 3 && std::wstring_view(argv[2]) == L"--segmented-complete";
    const bool incompleteResponse =
        argc == 3 && std::wstring_view(argv[2]) == L"--incomplete-response";
    const bool silentNoResponse =
        argc == 3 && std::wstring_view(argv[2]) == L"--silent-no-response";
    const bool relayMode = segmentedComplete || incompleteResponse || silentNoResponse;
    const char* const relayLabel = silentNoResponse ? "Silent" :
        (incompleteResponse ? "Incomplete" : "Segmented");
    const char* const relayTitle = silentNoResponse ? "RS09 Silent No Response" :
        (incompleteResponse ? "RS09 Incomplete Response" : "RS09 Segmented Complete");
    enum class ExitVerdict { NotRun, Pass, Fail, Inconclusive };
    ExitVerdict exitVerdict = ExitVerdict::NotRun;
    bool exitAttempted = false;
    bool confirmationAttempted = false;
    bool processIdentityConfirmed = false;
    constexpr DWORD testExitCode = 77;
    static_assert(testExitCode != 99 && testExitCode != STILL_ACTIVE,
                  "Use a distinct test exit code");
    const auto verdictName = [](ExitVerdict v) {
        switch (v) {
        case ExitVerdict::Pass: return "PASS";
        case ExitVerdict::Fail: return "FAIL";
        case ExitVerdict::Inconclusive: return "INCONCLUSIVE";
        default: return "NOT RUN";
        }
    };

    try {
        if (argc != 2 && !ownedProcessExit && !completeHttp500 && !relayMode) {
            std::cerr << "Usage: rs09_healthy_fixture <BookingBackend.exe> "
                         "[--owned-process-exit | --complete-http-500 | --segmented-complete | --incomplete-response | --silent-no-response]\n";
            return 2;
        }

        const fs::path backendPath(argv[1]);

        if (!backendPath.is_absolute() ||
            !fs::is_regular_file(backendPath)) {
            std::cerr << "Invalid BookingBackend executable path\n";
            return 2;
        }

        std::cout << "Backend path validation: PASS\n";

        const auto unique =
            std::chrono::steady_clock::now()
                .time_since_epoch().count();

        root = fs::absolute(fs::temp_directory_path()) /
            ("rs09-healthy-" + std::to_string(unique));

        if (!fs::create_directory(root)) {
            throw std::runtime_error(
                "Cannot create unique temporary directory");
        }

        ownsDirectory = true;

        std::cout << "Temporary directory creation: PASS\n";

        for (const auto* name : databaseFiles) {
            if (fs::exists(fs::symlink_status(root / name))) {
                throw std::runtime_error(
                    "Unexpected existing database file");
            }
        }

        const fs::path databasePath = root / "booking.db";
        const std::string path = databasePath.u8string();

        ownsDatabaseFiles = true;

        {
            SqliteBookingRepository store({
                path,
                2000ms,
                SqliteOpenMode::InitializeNew
            });

            std::cout << "Database initialization: PASS\n";

            {
                sqlite3* raw = nullptr;

                const int rc = sqlite3_open_v2(
                    path.c_str(),
                    &raw,
                    SQLITE_OPEN_READWRITE,
                    nullptr
                );

                std::unique_ptr<sqlite3, decltype(&sqlite3_close)>
                    seed(raw, sqlite3_close);

                if (rc != SQLITE_OK) {
                    throw std::runtime_error(
                        "Cannot open temporary database");
                }

                if (sqlite3_exec(
                    seed.get(),
                    "INSERT INTO rooms(id,name) "
                    "VALUES('room-01','Room 1');",
                    nullptr, nullptr, nullptr
                ) != SQLITE_OK) {
                    throw std::runtime_error("Room seed failed");
                }

                if (sqlite3_close(seed.get()) != SQLITE_OK) {
                    throw std::runtime_error(
                        "Seed connection close failed");
                }

                seed.release();
            }

            const auto roomsResult = store.listRooms();

            const auto* rooms =
                std::get_if<std::vector<Room>>(&roomsResult);

            if (!rooms || rooms->size() != 1 ||
                rooms->front().id != "room-01" ||
                rooms->front().name != "Room 1") {
                throw std::runtime_error("Room verification failed");
            }

            std::cout << "Initial room count: 1 - PASS\n";

            const auto snapshotResult = store.snapshot();

            const auto* snapshot =
                std::get_if<BookingSnapshot>(&snapshotResult);

            if (!snapshot || !snapshot->bookings.empty()) {
                throw std::runtime_error(
                    "Booking verification failed");
            }

            std::cout << "Initial booking count: 0 - PASS\n";
            if (relayMode) relayInitialDbVerified = true;

            if (completeHttp500) {
                const BookingRequest seedRequest{
                    "demo-003",
                    "room-01",
                    {UtcTime{std::chrono::milliseconds{1798794000000LL}},
                     UtcTime{std::chrono::milliseconds{1798797600000LL}}},
                    "Study session"};

                const UtcTime syntheticNow{
                    std::chrono::milliseconds{253402300800000LL}};

                const auto createResult =
                    store.createIfAvailable(seedRequest, syntheticNow);

                const auto *created =
                    std::get_if<BookingCreateResult>(&createResult);

                if (!created || !created->created) {
                    throw std::runtime_error(
                        "HTTP 500 booking seed failed");
                }

                const auto seededResult = store.snapshot();

                const auto *seededSnapshot =
                    std::get_if<BookingSnapshot>(&seededResult);

                if (!seededSnapshot ||
                    seededSnapshot->bookings.size() != 1) {
                    throw std::runtime_error(
                        "HTTP 500 seeded booking count invalid");
                }

                const auto &saved =
                    seededSnapshot->bookings.front();

                if (saved.id != seedRequest.id ||
                    saved.roomId != seedRequest.roomId ||
                    saved.interval.start != seedRequest.interval.start ||
                    saved.interval.end != seedRequest.interval.end ||
                    saved.syntheticLabel != seedRequest.syntheticLabel ||
                    saved.createdAt != syntheticNow ||
                    saved.version != created->booking.version) {
                    throw std::runtime_error(
                        "HTTP 500 seeded booking verification failed");
                }

                http500SeededBooking = saved;

                std::cout << "Synthetic booking creation: PASS\n";
                std::cout << "Seeded booking count: 1 - PASS\n";
                std::cout << "Seeded booking verification: PASS\n";
            }
        }

        std::cout << "Database initialization scope completed\n";

        WSADATA wsaData{};

        if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
            throw std::runtime_error("Winsock initialization failed");
        }

        winsockStarted = true;
        SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

        if (probe == INVALID_SOCKET) {
            throw std::runtime_error("Cannot create TCP socket");
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;

        int addressLength = sizeof(address);

        const bool selected =
            bind(probe,
                 reinterpret_cast<sockaddr*>(&address),
                 sizeof(address)) == 0 &&
            getsockname(probe,
                        reinterpret_cast<sockaddr*>(&address),
                        &addressLength) == 0;

        const auto port = ntohs(address.sin_port);

        const int closeResult = closesocket(probe);
        if (closeResult != 0) socketCleanupOk = false;

        if (!selected || port == 0 || closeResult != 0) {
            throw std::runtime_error("TCP port selection failed");
        }

        std::cout << "Selected loopback port: " << port << '\n';
        std::cout << "TCP port selection: PASS\n";
        job = CreateJobObjectW(nullptr, nullptr);

        if (job == nullptr) {
            throw std::runtime_error("Cannot create Job Object");
        }

        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;

        if (!SetInformationJobObject(
                job,
                JobObjectExtendedLimitInformation,
                &limits,
                sizeof(limits))) {
            throw std::runtime_error("Cannot configure Job Object");
        }

        std::wstring command =
            L"\"" + backendPath.wstring() + L"\" \"" +
            databasePath.wstring() + L"\" " +
            std::to_wstring(port);

        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);

        if (!CreateProcessW(
                backendPath.c_str(),
                command.data(),
                nullptr,
                nullptr,
                FALSE,
                CREATE_SUSPENDED,
                nullptr,
                nullptr,
                &startup,
                &child)) {
            throw std::runtime_error("Cannot start BookingBackend");
        }

        if (!AssignProcessToJobObject(job, child.hProcess)) {
            throw std::runtime_error("Cannot assign child to Job Object");
        }

        if (ResumeThread(child.hThread) == static_cast<DWORD>(-1)) {
            throw std::runtime_error("Cannot resume child process");
        }

        std::cout << "Owned child PID: "
                  << child.dwProcessId << '\n';

        std::cout << "Child process creation: PASS\n";

        // Readiness is separate from the measured HTTP requests.
        // A matching listener is only a snapshot of current ownership.
        const auto ownsListener = [&]() -> bool {
            if (WaitForSingleObject(child.hProcess, 0)
                    != WAIT_TIMEOUT) {
                throw std::runtime_error(
                    "Owned child is not running");
            }

            constexpr DWORD maxTableBytes = 4 * 1024 * 1024;
            DWORD bytes = 0;
            DWORD result = GetExtendedTcpTable(
                nullptr, &bytes, FALSE, AF_INET,
                TCP_TABLE_OWNER_PID_LISTENER, 0);

            if (result != ERROR_INSUFFICIENT_BUFFER ||
                bytes == 0 || bytes > maxTableBytes) {
                throw std::runtime_error(
                    "Cannot query TCP listener table");
            }

            // DWORD storage provides alignment for the Windows API.
            std::vector<DWORD> buffer(
                (bytes + sizeof(DWORD) - 1) / sizeof(DWORD));
            const std::size_t capacity =
                buffer.size() * sizeof(DWORD);

            result = GetExtendedTcpTable(
                buffer.data(), &bytes, FALSE, AF_INET,
                TCP_TABLE_OWNER_PID_LISTENER, 0);

            // The table can grow between the two queries.
            if (result == ERROR_INSUFFICIENT_BUFFER) {
                return false;
            }

            constexpr auto rowsOffset =
                offsetof(MIB_TCPTABLE_OWNER_PID, table);

            if (result != NO_ERROR || bytes > capacity ||
                bytes < rowsOffset) {
                throw std::runtime_error(
                    "TCP listener table query failed");
            }

            const auto* raw =
                reinterpret_cast<const unsigned char*>(buffer.data());

            DWORD count = 0;
            std::memcpy(&count, raw, sizeof(count));

            if (count > (bytes - rowsOffset) /
                            sizeof(MIB_TCPROW_OWNER_PID)) {
                throw std::runtime_error(
                    "Invalid TCP listener table size");
            }

            bool matched = false;

            for (DWORD i = 0; i < count; ++i) {
                MIB_TCPROW_OWNER_PID row{};
                std::memcpy(&row,
                    raw + rowsOffset +
                        static_cast<std::size_t>(i) * sizeof(row),
                    sizeof(row));

                if (static_cast<USHORT>(row.dwLocalPort)
                        != address.sin_port) {
                    continue;
                }

                if (row.dwLocalAddr != address.sin_addr.s_addr &&
                    row.dwLocalAddr != 0) {
                    continue;
                }

                if (row.dwState != MIB_TCP_STATE_LISTEN ||
                    row.dwOwningPid != child.dwProcessId ||
                    row.dwLocalAddr != address.sin_addr.s_addr ||
                    matched) {
                    throw std::runtime_error(
                        "Listener ownership is uncertain");
                }

                matched = true;
            }

            return matched &&
                WaitForSingleObject(child.hProcess, 0)
                    == WAIT_TIMEOUT;
        };

        const auto readyDeadline =
            std::chrono::steady_clock::now() + 5s;

        while (std::chrono::steady_clock::now() < readyDeadline) {
            if (ownsListener() &&
                std::chrono::steady_clock::now() <= readyDeadline) {
                readinessConfirmed = true;
                break;
            }

            Sleep(25);
        }

        if (!readinessConfirmed) {
            throw std::runtime_error(
                "Listener readiness deadline exceeded");
        }

        std::cout << "Listener ownership: PASS\n";
        std::cout << "Owned listener PID: "
                  << child.dwProcessId << '\n';
        std::cout << "Listener readiness: PASS\n";
        roomsReply.reason = "request not started";
        bookingsReply.reason = "request not started";

        // Read each response on its own TCP connection, in sequence.
        // A TCP snapshot is evidence of current ownership, not packet attribution.
        using Clock = std::chrono::steady_clock;
        constexpr std::size_t maxResponseBytes = 40960;

        const auto ownsConnection = [&](SOCKET connection) -> bool {
            sockaddr_in local{};
            int size = sizeof(local);
            if (getsockname(connection, reinterpret_cast<sockaddr*>(&local),
                            &size) != 0 || local.sin_family != AF_INET ||
                local.sin_addr.s_addr != address.sin_addr.s_addr) {
                throw std::runtime_error("Cannot identify client endpoint");
            }
            constexpr DWORD maxTableBytes = 4 * 1024 * 1024;
            DWORD bytes = 0;
            DWORD rc = GetExtendedTcpTable(nullptr, &bytes, FALSE, AF_INET,
                                          TCP_TABLE_OWNER_PID_ALL, 0);
            if (rc != ERROR_INSUFFICIENT_BUFFER || bytes == 0 ||
                bytes > maxTableBytes) {
                throw std::runtime_error("Cannot query TCP connection table");
            }
            std::vector<DWORD> buffer((bytes + sizeof(DWORD) - 1) / sizeof(DWORD));
            const auto capacity = buffer.size() * sizeof(DWORD);
            rc = GetExtendedTcpTable(buffer.data(), &bytes, FALSE, AF_INET,
                                     TCP_TABLE_OWNER_PID_ALL, 0);
            if (rc == ERROR_INSUFFICIENT_BUFFER) return false;
            constexpr auto offset = offsetof(MIB_TCPTABLE_OWNER_PID, table);
            if (rc != NO_ERROR || bytes < offset || bytes > capacity) {
                throw std::runtime_error("TCP connection table query failed");
            }
            const auto* raw = reinterpret_cast<const unsigned char*>(buffer.data());
            DWORD count = 0;
            std::memcpy(&count, raw, sizeof(count));
            if (count > (bytes - offset) / sizeof(MIB_TCPROW_OWNER_PID)) {
                throw std::runtime_error("Invalid TCP connection table size");
            }
            bool matched = false;
            for (DWORD i = 0; i < count; ++i) {
                MIB_TCPROW_OWNER_PID row{};
                std::memcpy(&row, raw + offset + static_cast<std::size_t>(i) * sizeof(row),
                            sizeof(row));
                if (row.dwState != MIB_TCP_STATE_ESTAB ||
                    row.dwLocalAddr != address.sin_addr.s_addr ||
                    static_cast<USHORT>(row.dwLocalPort) != address.sin_port ||
                    row.dwRemoteAddr != local.sin_addr.s_addr ||
                    static_cast<USHORT>(row.dwRemotePort) != local.sin_port) {
                    continue;
                }
                if (row.dwOwningPid != child.dwProcessId || matched) {
                    throw std::runtime_error("Connected endpoint ownership uncertain");
                }
                matched = true;
            }
            return matched && WaitForSingleObject(child.hProcess, 0) == WAIT_TIMEOUT;
        };

        // One absolute deadline is used for all send/receive operations.
        const auto waitSocket = [](SOCKET s, bool writing,
                                   Clock::time_point deadline,
                                   bool allowTimeout = false) -> bool {
            const auto now = Clock::now();

            if (now >= deadline) {
                if (allowTimeout)
                    return false;
                throw std::runtime_error("Socket deadline exceeded");
            }

            auto us = std::chrono::duration_cast<
                          std::chrono::microseconds>(deadline - now)
                          .count();

            if (us < 1)
                us = 1;

            timeval timeout{};
            timeout.tv_sec = static_cast<long>(us / 1000000);
            timeout.tv_usec = static_cast<long>(us % 1000000);

            fd_set io, errors;
            FD_ZERO(&io);
            FD_SET(s, &io);
            FD_ZERO(&errors);
            FD_SET(s, &errors);

            const int rc = select(
                0,
                writing ? nullptr : &io,
                writing ? &io : nullptr,
                &errors,
                &timeout);

            if (rc == SOCKET_ERROR || FD_ISSET(s, &errors)) {
                throw std::runtime_error("Socket readiness failed");
            }

            if (rc == 0) {
                if (allowTimeout)
                    return false;
                throw std::runtime_error("Socket deadline exceeded");
            }

            if (Clock::now() > deadline) {
                throw std::runtime_error("Socket deadline exceeded");
            }

            return true;
        };

        struct ReplyFrame {
            int status;
            std::size_t bodyStart;
            std::size_t bodyLength;
            bool usesContentLength;
        };

        // The controlled backend sends HTTP/1.1 with Content-Length.
        // Unsupported/ambiguous framing must never be accepted as complete.
        const auto parseFrame = [&](const std::string& wire, std::size_t headerEnd) {
            const std::string_view view(wire);
            const auto firstEnd = view.find("\r\n");
            if (firstEnd == std::string_view::npos || firstEnd > headerEnd) {
                throw std::runtime_error("Invalid HTTP status line");
            }
            const auto statusLine = view.substr(0, firstEnd);
            const auto digit = [](char c) { return c >= '0' && c <= '9'; };
            if (statusLine.size() < 13 || statusLine.substr(0, 9) != "HTTP/1.1 " ||
                !digit(statusLine[9]) || !digit(statusLine[10]) || !digit(statusLine[11]) ||
                statusLine[12] != ' ') {
                throw std::runtime_error("Unsupported HTTP status line");
            }
            for (unsigned char c : statusLine.substr(13)) {
                if ((c < 32 && c != '\t') || c == 127) {
                    throw std::runtime_error("Invalid HTTP reason phrase");
                }
            }
            const int status = (statusLine[9] - '0') * 100 +
                               (statusLine[10] - '0') * 10 + statusLine[11] - '0';
            if (status < 200 || status > 599) {
                throw std::runtime_error("Unsupported HTTP response status framing");
            }
            const auto trim = [](std::string_view value) {
                while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
                    value.remove_prefix(1);
                while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
                    value.remove_suffix(1);
                return value;
            };
            const auto tokenChar = [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') ||
                       std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
            };
            bool lengthSeen = false;
            std::size_t length = 0;
            for (std::size_t pos = firstEnd + 2; pos < headerEnd;) {
                const auto end = view.find("\r\n", pos);
                if (end == std::string_view::npos || end > headerEnd) {
                    throw std::runtime_error("Invalid HTTP header framing");
                }
                const auto line = view.substr(pos, end - pos);
                const auto colon = line.find(':');
                if (colon == std::string_view::npos || colon == 0) {
                    throw std::runtime_error("Invalid HTTP header");
                }
                std::string name(line.substr(0, colon));
                for (char& c : name) {
                    if (!tokenChar(c)) throw std::runtime_error("Invalid HTTP header name");
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 'a' - 'A');
                }
                const auto value = trim(line.substr(colon + 1));
                for (unsigned char c : value) {
                    if ((c < 32 && c != '\t') || c == 127) {
                        throw std::runtime_error("Invalid HTTP header value");
                    }
                }
                if (name == "transfer-encoding") {
                    throw std::runtime_error("Unsupported transfer encoding");
                }
                if (name == "content-encoding" && value != "identity") {
                    throw std::runtime_error("Unsupported content encoding");
                }
                if (name == "content-length") {
                    if (lengthSeen || value.empty()) {
                        throw std::runtime_error("Ambiguous Content-Length");
                    }
                    lengthSeen = true;
                    for (char c : value) {
                        if (!digit(c)) throw std::runtime_error("Invalid Content-Length");
                        const auto d = static_cast<std::size_t>(c - '0');
                        if (length > (maxResponseBytes - d) / 10) {
                            throw std::runtime_error("HTTP response size limit exceeded");
                        }
                        length = length * 10 + d;
                    }
                }
                pos = end + 2;
            }
            const std::size_t bodyStart = headerEnd + 4;
            if (status == 204 || status == 304) {
                if (status == 204 && lengthSeen) {
                    throw std::runtime_error("Invalid framing for HTTP 204");
                }
                length = 0;
            } else if (!lengthSeen) {
                throw std::runtime_error("Missing Content-Length; unsupported framing");
            }
            if (bodyStart > maxResponseBytes || length > maxResponseBytes - bodyStart) {
                throw std::runtime_error("HTTP response size limit exceeded");
            }
            return ReplyFrame{
                status,
                bodyStart,
                length,
                lengthSeen && status != 204 && status != 304};
        };

        // RS-09 Items 4, 5 and 6: shared, in-process loopback relay, one request.
        // Item 4 sends two batches; Item 5 withholds one byte and proves EOF.
        // Item 6 verifies the upstream reply but forwards nothing.
        // No worker thread is needed.
        const auto runSegmented = [&]() {
            struct Sockets {
                bool& cleanupOk;
                const char* label;
                SOCKET listener = INVALID_SOCKET;
                SOCKET client = INVALID_SOCKET;
                SOCKET relayClient = INVALID_SOCKET;
                SOCKET upstream = INVALID_SOCKET;

                ~Sockets() {
                    bool hadSocket = false;
                    for (SOCKET s : {upstream, relayClient, client, listener}) {
                        if (s != INVALID_SOCKET) {
                            hadSocket = true;
                            if (closesocket(s) != 0) cleanupOk = false;
                        }
                    }
                    std::cout << label << " relay socket cleanup: "
                              << (!hadSocket ? "NOT RUN" : (cleanupOk ? "PASS" : "FAIL"))
                              << '\n';
                }
            } sockets{socketCleanupOk, relayLabel};

            const auto verifyProcess = [&]() {
                BOOL inJob = FALSE;
                return WaitForSingleObject(child.hProcess, 0) == WAIT_TIMEOUT &&
                    GetProcessId(child.hProcess) == child.dwProcessId &&
                    job != nullptr &&
                    IsProcessInJob(child.hProcess, job, &inJob) &&
                    inJob && ownsListener();
            };
            if (!verifyProcess())
                throw std::runtime_error("Segmented backend process identity uncertain");

            const auto nonblocking = [](SOCKET s) {
                u_long enabled = 1;
                if (ioctlsocket(s, FIONBIO, &enabled) != 0)
                    throw std::runtime_error("Segmented nonblocking socket setup failed");
            };
            const auto openSocket = [&](SOCKET& slot) {
                slot = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                if (slot == INVALID_SOCKET)
                    throw std::runtime_error("Segmented socket creation failed");
                nonblocking(slot);
            };

            openSocket(sockets.listener);
            const BOOL exclusive = TRUE;
            if (setsockopt(sockets.listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                           reinterpret_cast<const char*>(&exclusive),
                           sizeof(exclusive)) != 0)
                throw std::runtime_error("Segmented relay exclusive bind setup failed");
            sockaddr_in relayAddress{};
            relayAddress.sin_family = AF_INET;
            relayAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            relayAddress.sin_port = 0;
            int length = sizeof(relayAddress);
            if (bind(sockets.listener, reinterpret_cast<const sockaddr*>(&relayAddress),
                     sizeof(relayAddress)) != 0 ||
                getsockname(sockets.listener, reinterpret_cast<sockaddr*>(&relayAddress),
                            &length) != 0 ||
                relayAddress.sin_port == 0 || relayAddress.sin_port == address.sin_port ||
                relayAddress.sin_family != AF_INET ||
                relayAddress.sin_addr.s_addr != address.sin_addr.s_addr ||
                listen(sockets.listener, 1) != 0)
                throw std::runtime_error("Segmented relay listener setup failed");

            const DWORD fixturePid = GetCurrentProcessId();
            const auto setupDeadline = Clock::now() + 5s;
            const auto connectTo = [&](SOCKET& slot, const sockaddr_in& destination) {
                openSocket(slot);
                if (connect(slot, reinterpret_cast<const sockaddr*>(&destination),
                            sizeof(destination)) == SOCKET_ERROR) {
                    if (WSAGetLastError() != WSAEWOULDBLOCK)
                        throw std::runtime_error("Segmented connect failed");
                    waitSocket(slot, true, setupDeadline);
                    int error = 0;
                    int size = sizeof(error);
                    if (getsockopt(slot, SOL_SOCKET, SO_ERROR,
                                   reinterpret_cast<char*>(&error), &size) != 0 || error != 0)
                        throw std::runtime_error("Segmented connect failed");
                }
                if (Clock::now() > setupDeadline)
                    throw std::runtime_error("Segmented connection setup deadline exceeded");
            };

            connectTo(sockets.client, relayAddress);
            while (sockets.relayClient == INVALID_SOCKET) {
                waitSocket(sockets.listener, false, setupDeadline);
                sockets.relayClient = accept(sockets.listener, nullptr, nullptr);
                if (sockets.relayClient == INVALID_SOCKET &&
                    WSAGetLastError() != WSAEWOULDBLOCK)
                    throw std::runtime_error("Segmented relay accept failed");
            }
            nonblocking(sockets.relayClient);
            connectTo(sockets.upstream, address);

            const auto endpoint = [&](SOCKET s, bool peer) {
                sockaddr_in result{};
                int size = sizeof(result);
                const int rc = peer
                    ? getpeername(s, reinterpret_cast<sockaddr*>(&result), &size)
                    : getsockname(s, reinterpret_cast<sockaddr*>(&result), &size);
                if (rc != 0 || size != sizeof(result) ||
                    result.sin_family != AF_INET ||
                    result.sin_addr.s_addr != htonl(INADDR_LOOPBACK) ||
                    result.sin_port == 0)
                    throw std::runtime_error("Segmented endpoint identity uncertain");
                return result;
            };
            const auto sameEndpoint = [](const sockaddr_in& a, const sockaddr_in& b) {
                return a.sin_family == b.sin_family &&
                    a.sin_addr.s_addr == b.sin_addr.s_addr &&
                    a.sin_port == b.sin_port;
            };
            const auto clientLocal = endpoint(sockets.client, false);
            const auto clientPeer = endpoint(sockets.client, true);
            const auto relayLocal = endpoint(sockets.relayClient, false);
            const auto relayPeer = endpoint(sockets.relayClient, true);
            const auto upstreamLocal = endpoint(sockets.upstream, false);
            const auto upstreamPeer = endpoint(sockets.upstream, true);
            if (!sameEndpoint(clientPeer, relayAddress) ||
                !sameEndpoint(relayLocal, relayAddress) ||
                !sameEndpoint(relayPeer, clientLocal) ||
                !sameEndpoint(upstreamPeer, address))
                throw std::runtime_error("Segmented endpoint pairing uncertain");

            // Require a distinct, exact row for both sides of both connections,
            // together with the two exact loopback listener rows.
            const auto ownsAllPaths = [&]() -> bool {
                constexpr DWORD maxTableBytes = 4 * 1024 * 1024;
                DWORD bytes = 0;
                DWORD rc = GetExtendedTcpTable(nullptr, &bytes, FALSE, AF_INET,
                                               TCP_TABLE_OWNER_PID_ALL, 0);
                if (rc != ERROR_INSUFFICIENT_BUFFER || bytes == 0 || bytes > maxTableBytes)
                    throw std::runtime_error("Segmented TCP table size query failed");
                std::vector<DWORD> table((bytes + sizeof(DWORD) - 1) / sizeof(DWORD));
                const auto capacity = table.size() * sizeof(DWORD);
                rc = GetExtendedTcpTable(table.data(), &bytes, FALSE, AF_INET,
                                         TCP_TABLE_OWNER_PID_ALL, 0);
                if (rc == ERROR_INSUFFICIENT_BUFFER) return false;
                constexpr auto offset = offsetof(MIB_TCPTABLE_OWNER_PID, table);
                if (rc != NO_ERROR || bytes > capacity || bytes < offset)
                    throw std::runtime_error("Segmented TCP table query failed");
                const auto* raw = reinterpret_cast<const unsigned char*>(table.data());
                DWORD count = 0;
                std::memcpy(&count, raw, sizeof(count));
                if (count > (bytes - offset) / sizeof(MIB_TCPROW_OWNER_PID))
                    throw std::runtime_error("Segmented TCP table row count invalid");
                struct ExpectedRow {
                    sockaddr_in local;
                    sockaddr_in remote;
                    DWORD pid;
                    bool listener;
                    unsigned matches = 0;
                };
                ExpectedRow expected[] = {
                    {relayAddress, {}, fixturePid, true},
                    {address, {}, child.dwProcessId, true},
                    {clientLocal, clientPeer, fixturePid, false},
                    {relayLocal, relayPeer, fixturePid, false},
                    {upstreamLocal, upstreamPeer, fixturePid, false},
                    {upstreamPeer, upstreamLocal, child.dwProcessId, false}
                };
                for (DWORD i = 0; i < count; ++i) {
                    MIB_TCPROW_OWNER_PID row{};
                    std::memcpy(&row, raw + offset + static_cast<std::size_t>(i) *
                                sizeof(row), sizeof(row));
                    for (auto& want : expected) {
                        if (static_cast<USHORT>(row.dwLocalPort) != want.local.sin_port)
                            continue;
                        if (want.listener) {
                            if (row.dwState != MIB_TCP_STATE_LISTEN ||
                                (row.dwLocalAddr != want.local.sin_addr.s_addr &&
                                 row.dwLocalAddr != 0))
                                continue;
                            if (row.dwLocalAddr != want.local.sin_addr.s_addr)
                                throw std::runtime_error("Segmented wildcard listener observed");
                        } else {
                            if (row.dwState != MIB_TCP_STATE_ESTAB ||
                                row.dwLocalAddr != want.local.sin_addr.s_addr ||
                                row.dwRemoteAddr != want.remote.sin_addr.s_addr ||
                                static_cast<USHORT>(row.dwRemotePort) != want.remote.sin_port)
                                continue;
                        }
                        if (row.dwOwningPid != want.pid || ++want.matches != 1)
                            throw std::runtime_error("Segmented TCP path ownership uncertain");
                    }
                }
                for (const auto& want : expected)
                    if (want.matches != 1) return false;
                return true;
            };
            bool pathsOwned = false;
            while (Clock::now() < setupDeadline) {
                if (ownsAllPaths() && verifyProcess() && Clock::now() <= setupDeadline) {
                    pathsOwned = true;
                    break;
                }
                Sleep(10);
            }
            if (!pathsOwned)
                throw std::runtime_error("Segmented TCP path ownership deadline exceeded");
            std::cout << "Relay listener: 127.0.0.1:" << ntohs(relayAddress.sin_port)
                      << "; PID=" << fixturePid << "; ownership=PASS\n"
                      << "Client/relay path: 127.0.0.1:" << ntohs(clientLocal.sin_port)
                      << " (PID=" << fixturePid << ") <-> 127.0.0.1:"
                      << ntohs(relayLocal.sin_port) << " (PID=" << fixturePid
                      << "); both endpoint ownership=PASS\n"
                      << "Relay/backend path: 127.0.0.1:" << ntohs(upstreamLocal.sin_port)
                      << " (PID=" << fixturePid << ") <-> 127.0.0.1:"
                      << ntohs(upstreamPeer.sin_port) << " (PID=" << child.dwProcessId
                      << "); both endpoint ownership=PASS\n";

            if (silentNoResponse) {
                std::cout << "Silent setup identity: PASS; original_handle_PID="
                          << child.dwProcessId
                          << "; Job Object membership=PASS; both listeners=PASS"
                             "; four connected endpoints=PASS; relay_accept=PASS\n";
            }

            // The relay represents the target backend and forwards the
            // origin-form request unchanged, including the backend authority.
            const std::string query = "GET /api/rooms HTTP/1.1\r\nHost: 127.0.0.1:" +
                std::to_string(port) +
                "\r\nAccept: application/json\r\nConnection: close\r\n\r\n";
            Clock::time_point start{};
            Clock::time_point deadline{};
            const auto elapsed = [&](Clock::time_point when) {
                return std::chrono::duration<double, std::milli>(when - start).count();
            };
            const auto sendAll = [&](SOCKET s, std::string_view data) {
                std::size_t sent = 0;
                while (sent < data.size()) {
                    waitSocket(s, true, deadline);
                    const int n = send(s, data.data() + sent,
                                       static_cast<int>(data.size() - sent), 0);
                    if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
                        continue;
                    if (n <= 0)
                        throw std::runtime_error("Segmented send failed");
                    sent += static_cast<std::size_t>(n);
                    if (Clock::now() > deadline)
                        throw std::runtime_error("Segmented send deadline exceeded");
                }
            };

            // Read only observed bytes (including one overflow-detection byte).
            // All receiving operations share the original absolute deadline.
            const auto receiveMore = [&](SOCKET s, std::string& wire, std::size_t limit,
                                         Clock::time_point& receivedAt) {
                char block[4096];
                for (;;) {
                    try {
                        if (silentNoResponse) {
                            while (!waitSocket(s, false, deadline, true)) {
                                if (Clock::now() >= deadline)
                                    throw std::runtime_error("Silent receive deadline reached without complete input");
                            }
                        } else {
                            waitSocket(s, false, deadline);
                        }
                    } catch (...) {
                        if (silentNoResponse)
                            std::cerr << "Silent receive wait ended; buffered_bytes="
                                      << wire.size() << "; elapsed_ms=" << elapsed(Clock::now()) << '\n';
                        std::cerr << "Segmented receive wait ended; buffered_bytes="
                                  << wire.size() << "; elapsed_ms=" << elapsed(Clock::now())
                                  << '\n';
                        throw;
                    }
                    const auto allowance = limit - wire.size() + 1;
                    const int n = recv(s, block,
                        static_cast<int>((std::min)(sizeof(block), allowance)), 0);
                    const int error = n == SOCKET_ERROR ? WSAGetLastError() : 0;
                    receivedAt = Clock::now();
                    if (n == SOCKET_ERROR && error == WSAEWOULDBLOCK) continue;
                    if (n <= 0) {
                        if (silentNoResponse)
                            std::cerr << "Silent receive ended; recv=" << n
                                      << "; WSA=" << error << "; buffered_bytes=" << wire.size()
                                      << "; elapsed_ms=" << elapsed(receivedAt) << '\n';
                        std::cerr << "Segmented receive ended; buffered_bytes=" << wire.size()
                                  << "; elapsed_ms=" << elapsed(receivedAt) << '\n';
                        throw std::runtime_error("Segmented response/request incomplete or receive failed");
                    }
                    wire.append(block, static_cast<std::size_t>(n));
                    if (receivedAt > deadline || wire.size() > limit) {
                        std::cerr << "Segmented receive outside limits; received_bytes="
                                  << wire.size() << "; elapsed_ms=" << elapsed(receivedAt) << '\n';
                        throw std::runtime_error(receivedAt > deadline
                            ? "Segmented receive deadline exceeded"
                            : "Segmented receive size limit exceeded");
                    }
                    return;
                }
            };
            const auto updateFrame = [&](const std::string& wire,
                                         std::optional<ReplyFrame>& frame) {
                if (!frame) {
                    const auto headerEnd = wire.find("\r\n\r\n");
                    if (headerEnd != std::string::npos)
                        frame = parseFrame(wire, headerEnd);
                }
                if (!frame) return 0U;
                const auto total = frame->bodyStart + frame->bodyLength;
                if (wire.size() > total)
                    throw std::runtime_error("Segmented unexpected extra HTTP bytes");
                return wire.size() == total ? 1U : 0U;
            };

            start = Clock::now();
            deadline = start + 2s;
            sendAll(sockets.client, query);
            const auto requestSentAt = Clock::now();
            std::string relayedRequest;
            Clock::time_point requestReceivedAt{};
            while (relayedRequest.size() < query.size())
                receiveMore(sockets.relayClient, relayedRequest, query.size(), requestReceivedAt);
            if (relayedRequest != query) {
                relayKnownFailure = true;
                throw std::runtime_error("Segmented request bytes differ");
            }
            sendAll(sockets.upstream, relayedRequest);
            const auto requestForwardedAt = Clock::now();
            std::cout << "Client requests fully sent: 1; upstream requests forwarded: 1"
                      << "; request bytes=" << relayedRequest.size() << '\n';
            if (silentNoResponse) {
                std::cout << "Silent request identity: PASS; client_sent_bytes=" << query.size()
                          << "; relay_received_bytes=" << relayedRequest.size()
                          << "; upstream_sent_bytes=" << relayedRequest.size()
                          << "; client_sent_ms=" << elapsed(requestSentAt)
                          << "; relay_received_ms=" << elapsed(requestReceivedAt)
                          << "; upstream_sent_ms=" << elapsed(requestForwardedAt)
                          << "; deadline_ms=2000\n";
            }

            std::string upstreamWire;
            std::optional<ReplyFrame> upstreamFrame;
            Clock::time_point upstreamAt{};
            unsigned upstreamComplete = 0;
            try {
                while (upstreamComplete == 0) {
                    receiveMore(sockets.upstream, upstreamWire, maxResponseBytes, upstreamAt);
                    upstreamComplete = updateFrame(upstreamWire, upstreamFrame);
                }
            } catch (...) {
                if (silentNoResponse) {
                    std::cout << "Silent upstream incomplete evidence: response_bytes="
                              << upstreamWire.size() << "; completed_responses=" << upstreamComplete;
                    if (upstreamFrame)
                        std::cout << "; HTTP=" << upstreamFrame->status
                                  << "; Content-Length=" << upstreamFrame->bodyLength
                                  << "; received_body_bytes=" << upstreamWire.size() - upstreamFrame->bodyStart;
                    else
                        std::cout << "; HTTP=NOT VERIFIED; Content-Length=NOT VERIFIED";
                    std::cout << "; observation_end_ms=" << elapsed(Clock::now())
                              << "; diagnosis=Unknown/INCONCLUSIVE; automatic_action=NONE\n";
                }
                throw;
            }
            if (upstreamFrame->status != 200) {
                // A complete, owned response with an unexpected status is FAIL.
                if (!verifyProcess())
                    throw std::runtime_error("Segmented backend identity uncertain after response");
                relayKnownFailure = true;
                throw std::runtime_error("Segmented unexpected backend HTTP status");
            }
            if (!upstreamFrame->usesContentLength || upstreamFrame->bodyLength < 2)
                throw std::runtime_error(silentNoResponse
                    ? "Silent upstream body requires valid room JSON and Content-Length"
                    : (incompleteResponse
                        ? "Incomplete upstream body requires Content-Length of at least two bytes"
                        : "Segmented body cannot be split into two nonempty parts"));

            const auto cut = upstreamFrame->bodyStart + upstreamFrame->bodyLength / 2;
            std::cout << "Upstream complete reply bytes=" << upstreamWire.size()
                      << "; HTTP=" << upstreamFrame->status
                      << "; Content-Length=" << upstreamFrame->bodyLength
                      << "; upstream_received_ms=" << elapsed(upstreamAt) << '\n';

            if (incompleteResponse || silentNoResponse) {
                // The upstream response must be valid independently of what the
                // relay will forward. Never parse the truncated body as JSON.
                const auto bodyBegin = upstreamWire.begin() +
                    static_cast<std::ptrdiff_t>(upstreamFrame->bodyStart);
                const bool rawNul = std::find(upstreamWire.begin(), upstreamWire.end(), '\0') !=
                    upstreamWire.end();
                const auto body = rawNul
                    ? nlohmann::json(nlohmann::json::value_t::discarded)
                    : nlohmann::json::parse(bodyBegin, upstreamWire.end(), nullptr, false);
                const auto expected = nlohmann::json::parse(
                    R"({"rooms":[{"id":"room-01","name":"Room 1"}]})");
                const bool jsonOk = !body.is_discarded() && body == expected;
                std::cout << relayLabel << " upstream verification: "
                          << (jsonOk ? "PASS" : "FAIL")
                          << "; HTTP=" << upstreamFrame->status
                          << "; response_bytes=" << upstreamWire.size()
                          << "; Content-Length=" << upstreamFrame->bodyLength
                          << "; received_body_bytes=" << upstreamWire.size() - upstreamFrame->bodyStart
                          << "; completed_responses=" << upstreamComplete
                          << "; JSON=" << (jsonOk ? "PASS" : "FAIL") << '\n';
                if (!jsonOk) {
                    relayKnownFailure = true;
                    throw std::runtime_error(silentNoResponse
                        ? "Silent upstream JSON or raw NUL mismatch"
                        : "Incomplete upstream JSON or raw NUL mismatch");
                }
            }

            if (silentNoResponse) {
                // The complete verified response remains at the relay. Neither
                // end of the client connection is closed or half-closed here.
                // Upstream FIN, if any, is never propagated to the client.
                std::size_t relayBytesSentToClient = 0;
                std::string clientWire;
                std::optional<ReplyFrame> clientFrame;
                unsigned clientComplete = 0;
                bool upstreamClosed = false;
                bool clientEof = false;
                bool clientReset = false;
                bool clientTimeout = false;
                unsigned waitCalls = 0;
                Clock::time_point lastByteAt{}, clientEventAt{}, upstreamEofAt{}, observationEnd{};
                const auto observationStart = Clock::now();

                const auto reportSilent = [&](const char* reason) {
                    std::cout << "Silent relay forwarding: sent_bytes=" << relayBytesSentToClient
                              << "; withheld_bytes=" << upstreamWire.size() - relayBytesSentToClient
                              << '\n';
                    std::cout << "Silent client HTTP=";
                    if (clientFrame) std::cout << clientFrame->status;
                    else std::cout << "NOT OBSERVED";
                    std::cout << "; response_bytes=" << clientWire.size()
                              << "; completed_responses=" << clientComplete
                              << "; Timeout=" << (clientTimeout ? "YES" : "NO")
                              << "; EOF=" << (clientEof ? "YES" : "NO")
                              << "; Reset=" << (clientReset ? "YES" : "NO")
                              << "; observation_start_ms=" << elapsed(observationStart)
                              << "; observation_end_ms="
                              << elapsed(observationEnd == Clock::time_point{} ? Clock::now() : observationEnd)
                              << "; wait_calls=" << waitCalls
                              << "; last_byte_ms=";
                    if (!clientWire.empty()) std::cout << elapsed(lastByteAt);
                    else std::cout << "NOT OBSERVED";
                    std::cout << "; event_ms=";
                    if (clientEventAt != Clock::time_point{}) std::cout << elapsed(clientEventAt);
                    else std::cout << "NOT OBSERVED";
                    std::cout << "; upstream_EOF=" << (upstreamClosed ? "OBSERVED" : "NOT OBSERVED")
                              << "; upstream_eof_ms=";
                    if (upstreamClosed) std::cout << elapsed(upstreamEofAt);
                    else std::cout << "NOT OBSERVED";
                    std::cout << "; diagnosis=Unknown/INCONCLUSIVE; automatic_action=NONE"
                              << "; reason=" << reason << '\n';
                };

                if (observationStart >= deadline) {
                    reportSilent("observation began at or after deadline");
                    throw std::runtime_error("Silent observation did not begin before deadline");
                }

                // Observe the real nonblocking client socket and, until its
                // EOF, the upstream socket. A zero-time boundary probe checks
                // pending events but cannot extend the observation window.
                // A ready event whose timing is uncertain fails closed.
                for (;;) {
                    const auto now = Clock::now();
                    const bool boundary = now >= deadline;
                    fd_set available, errors;
                    FD_ZERO(&available);
                    FD_ZERO(&errors);
                    FD_SET(sockets.client, &available);
                    FD_SET(sockets.client, &errors);
                    if (!upstreamClosed) {
                        FD_SET(sockets.upstream, &available);
                        FD_SET(sockets.upstream, &errors);
                    }

                    timeval timeout{};
                    if (!boundary) {
                        const auto us = std::chrono::ceil<std::chrono::microseconds>(
                            deadline - now).count();
                        timeout.tv_sec = static_cast<long>(us / 1000000);
                        timeout.tv_usec = static_cast<long>(us % 1000000);
                        ++waitCalls;
                    }
                    const int rc = select(0, &available, nullptr, &errors, &timeout);
                    const int selectError = rc == SOCKET_ERROR ? WSAGetLastError() : 0;
                    const auto selectedAt = Clock::now();
                    if (rc == SOCKET_ERROR) {
                        observationEnd = selectedAt;
                        std::cerr << "Silent observation select failed; WSA=" << selectError
                                  << "; elapsed_ms=" << elapsed(selectedAt) << '\n';
                        reportSilent("select failed");
                        throw std::runtime_error("Silent stream observation select failed");
                    }
                    if (rc == 0) {
                        if (!boundary) {
                            // Windows may report timeout early: recompute the
                            // remaining duration, never start a new window.
                            continue;
                        }
                        observationEnd = selectedAt;
                        if (waitCalls == 0 || selectedAt < deadline) {
                            reportSilent("deadline observation not proven");
                            throw std::runtime_error("Silent deadline observation uncertain");
                        }
                        clientTimeout = true;
                        break;
                    }

                    const bool clientReady = FD_ISSET(sockets.client, &available) != 0;
                    const bool clientError = FD_ISSET(sockets.client, &errors) != 0;
                    if (clientReady || clientError) {
                        char block[4096];
                        const int n = recv(sockets.client, block, sizeof(block), 0);
                        const int error = n == SOCKET_ERROR ? WSAGetLastError() : 0;
                        const auto observedAt = Clock::now();
                        const bool uncertainTiming = boundary || selectedAt >= deadline ||
                            observedAt >= deadline;
                        if (n == SOCKET_ERROR && error == WSAEWOULDBLOCK &&
                            !clientError && !uncertainTiming) {
                            // A transient readiness race is not evidence of
                            // EOF, reset or a timeout. Continue below.
                        } else {
                            observationEnd = observedAt;
                            clientEventAt = observedAt;
                            if (n > 0) {
                                clientWire.append(block, static_cast<std::size_t>(n));
                                lastByteAt = observedAt;
                                // Report only framing actually received in
                                // this read; no attempt to finish a response.
                                try {
                                    clientComplete = updateFrame(clientWire, clientFrame);
                                } catch (...) {
                                    // Malformed or extra client bytes are still
                                    // a contradiction of the silent scenario.
                                }
                            } else if (n == 0) {
                                clientEof = true;
                            } else {
                                clientReset = error == WSAECONNRESET;
                                std::cerr << "Silent client recv error: WSA=" << error
                                          << "; elapsed_ms=" << elapsed(observedAt) << '\n';
                            }
                            const char* reason = n > 0 ? "unexpected client bytes" :
                                (n == 0 ? "unexpected client EOF" :
                                 (clientReset ? "unexpected client reset" : "client socket error"));
                            reportSilent(uncertainTiming ? "client event timing uncertain at deadline" : reason);
                            if (uncertainTiming)
                                throw std::runtime_error("Silent client event timing uncertain at deadline");
                            relayKnownFailure = n > 0 || n == 0 || clientReset;
                            throw std::runtime_error(reason);
                        }
                    }

                    if (!upstreamClosed &&
                        (FD_ISSET(sockets.upstream, &available) || FD_ISSET(sockets.upstream, &errors))) {
                        const bool upstreamError = FD_ISSET(sockets.upstream, &errors) != 0;
                        char extra;
                        const int n = recv(sockets.upstream, &extra, 1, 0);
                        const int error = n == SOCKET_ERROR ? WSAGetLastError() : 0;
                        const auto observedAt = Clock::now();
                        const bool uncertainTiming = boundary || selectedAt >= deadline ||
                            observedAt >= deadline;
                        if (n == SOCKET_ERROR && error == WSAEWOULDBLOCK &&
                            !upstreamError && !uncertainTiming)
                            continue;
                        if (n == 0 && !upstreamError && !uncertainTiming) {
                            upstreamClosed = true;
                            upstreamEofAt = observedAt;
                            continue;
                        }
                        observationEnd = observedAt;
                        std::cerr << "Silent upstream observation event: recv=" << n
                                  << "; WSA=" << error << "; elapsed_ms=" << elapsed(observedAt)
                                  << '\n';
                        const char* reason = uncertainTiming ? "upstream event timing uncertain at deadline" :
                            (n > 0 ? "unexpected upstream extra HTTP bytes" : "upstream socket error");
                        reportSilent(reason);
                        if (!uncertainTiming && n > 0) relayKnownFailure = true;
                        throw std::runtime_error(reason);
                    }
                    if (boundary) {
                        // No pending readiness may be silently ignored at the
                        // cutoff, including an inconsistent select result.
                        observationEnd = Clock::now();
                        reportSilent("unresolved readiness at deadline");
                        throw std::runtime_error("Silent readiness uncertain at deadline");
                    }
                }

                reportSilent("deadline reached with no client activity");
                if (relayBytesSentToClient != 0 || !clientWire.empty() || clientComplete != 0 ||
                    clientEof || clientReset || !clientTimeout)
                    throw std::runtime_error("Silent expected zero bytes and zero completed responses");
                std::cout << "Silent upstream extra-byte observation: PASS\n";
                if (!verifyProcess())
                    throw std::runtime_error("Silent backend identity uncertain after timeout");
                std::cout << "Owned backend after reply: PASS; PID=" << child.dwProcessId
                          << "; listener_port=" << port << '\n';
                relayEvidence = true;
                return;
            }

            if (incompleteResponse) {
                // Keep the exact upstream headers, including Content-Length.
                // Withhold only the last byte; send an orderly half-close.
                const std::size_t forwardedSize = upstreamWire.size() - 1;
                const auto forwardStart = Clock::now();
                sendAll(sockets.relayClient, std::string_view(upstreamWire).substr(0, forwardedSize));
                const auto forwardEnd = Clock::now();
                std::cout << "Incomplete relay forwarding: sent_bytes=" << forwardedSize
                          << "; withheld_bytes=" << upstreamWire.size() - forwardedSize
                          << "; send_start_ms=" << elapsed(forwardStart)
                          << "; send_end_ms=" << elapsed(forwardEnd) << '\n';
                if (shutdown(sockets.relayClient, SD_SEND) != 0)
                    throw std::runtime_error("Incomplete relay shutdown SD_SEND failed");
                const auto shutdownAt = Clock::now();
                if (shutdownAt > deadline)
                    throw std::runtime_error("Incomplete relay shutdown exceeded deadline");
                std::cout << "Incomplete relay shutdown: PASS; mode=SD_SEND; shutdown_ms="
                          << elapsed(shutdownAt) << '\n';

                std::string clientWire;
                std::optional<ReplyFrame> clientFrame;
                unsigned clientComplete = 0;
                bool upstreamClosed = false;
                bool clientClosed = false;
                bool sawClientBytes = false;
                Clock::time_point lastByteAt{}, eofAt{};
                const auto reportClient = [&](const char* classification, const char* eof) {
                    std::cout << "Incomplete client HTTP=";
                    if (clientFrame) std::cout << clientFrame->status;
                    else std::cout << "UNKNOWN";
                    std::cout << "; response_bytes=" << clientWire.size();
                    if (clientFrame) {
                        const auto receivedBody = clientWire.size() - clientFrame->bodyStart;
                        std::cout << "; Content-Length=" << clientFrame->bodyLength
                                  << "; received_body_bytes=" << receivedBody
                                  << "; missing_body_bytes=";
                        if (receivedBody <= clientFrame->bodyLength)
                            std::cout << clientFrame->bodyLength - receivedBody;
                        else
                            std::cout << "EXTRA";
                    } else {
                        std::cout << "; Content-Length=UNKNOWN; received_body_bytes=UNKNOWN"
                                     "; missing_body_bytes=UNKNOWN";
                    }
                    std::cout << "; last_byte_ms=";
                    if (sawClientBytes) std::cout << elapsed(lastByteAt);
                    else std::cout << "NOT OBSERVED";
                    std::cout << "; eof_ms=";
                    if (clientClosed) std::cout << elapsed(eofAt);
                    else std::cout << "NOT OBSERVED";
                    std::cout << "; completed_responses=" << clientComplete
                              << "; EOF=" << eof << "; classification=" << classification
                              << "; diagnosis=Unknown/INCONCLUSIVE; JSON=NOT VERIFIED\n";
                };

                // Observe both streams using the same original deadline. A
                // readable socket still requires recv(): EOF is specifically
                // a zero return with positive capacity, not SOCKET_ERROR.
                // Allow the already-framed upstream response to stay open.
                while (!clientClosed || !upstreamClosed) {
                    const auto now = Clock::now();
                    if (now >= deadline) {
                        if (!clientClosed) {
                            reportClient("Unknown", "NOT OBSERVED");
                            throw std::runtime_error("Incomplete client EOF not observed before deadline");
                        }
                        break;
                    }
                    fd_set available, errors;
                    FD_ZERO(&available);
                    FD_ZERO(&errors);
                    if (!clientClosed) {
                        FD_SET(sockets.client, &available);
                        FD_SET(sockets.client, &errors);
                    }
                    if (!upstreamClosed) {
                        FD_SET(sockets.upstream, &available);
                        FD_SET(sockets.upstream, &errors);
                    }
                    auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        deadline - now).count();
                    if (us < 1) us = 1;
                    timeval timeout{};
                    timeout.tv_sec = static_cast<long>(us / 1000000);
                    timeout.tv_usec = static_cast<long>(us % 1000000);
                    const int rc = select(0, &available, nullptr, &errors, &timeout);
                    if (rc == SOCKET_ERROR)
                        throw std::runtime_error("Incomplete stream observation select failed");
                    if (rc == 0) continue;

                    if (!clientClosed &&
                        (FD_ISSET(sockets.client, &available) || FD_ISSET(sockets.client, &errors))) {
                        char block[4096];
                        // Read at least one byte even at the cap to distinguish
                        // overflow from genuine EOF. Never use a zero-length recv.
                        const auto allowance = maxResponseBytes - clientWire.size() + 1;
                        const int capacity = static_cast<int>((std::min)(sizeof(block), allowance));
                        const int n = recv(sockets.client, block, capacity, 0);
                        const int error = n == SOCKET_ERROR ? WSAGetLastError() : 0;
                        const auto at = Clock::now();
                        if (n == SOCKET_ERROR && error == WSAEWOULDBLOCK &&
                            !FD_ISSET(sockets.client, &errors)) {
                            // Retry readiness within the same deadline.
                        } else if (n == SOCKET_ERROR || n < 0) {
                            reportClient("Unknown", "NOT OBSERVED");
                            std::cerr << "Incomplete client receive error: WSA=" << error << '\n';
                            throw std::runtime_error("Incomplete client socket receive failed (not EOF)");
                        } else if (FD_ISSET(sockets.client, &errors)) {
                            reportClient("Unknown", "NOT OBSERVED");
                            throw std::runtime_error("Incomplete client socket readiness error (not EOF)");
                        } else if (at > deadline) {
                            reportClient("Unknown", "NOT VERIFIED");
                            throw std::runtime_error("Incomplete client receive or EOF exceeded deadline");
                        } else if (n == 0) {
                            clientClosed = true;
                            eofAt = at;
                        } else {
                            clientWire.append(block, static_cast<std::size_t>(n));
                            sawClientBytes = true;
                            lastByteAt = at;
                            if (clientWire.size() > maxResponseBytes)
                                throw std::runtime_error("Incomplete client response size limit exceeded");
                            clientComplete = updateFrame(clientWire, clientFrame);
                        }
                    }

                    if (!upstreamClosed &&
                        (FD_ISSET(sockets.upstream, &available) || FD_ISSET(sockets.upstream, &errors))) {
                        char extra{};
                        const int n = recv(sockets.upstream, &extra, 1, 0);
                        const int error = n == SOCKET_ERROR ? WSAGetLastError() : 0;
                        const auto at = Clock::now();
                        if (n == SOCKET_ERROR && error == WSAEWOULDBLOCK &&
                            !FD_ISSET(sockets.upstream, &errors)) {
                            continue;
                        }
                        if (n == SOCKET_ERROR || n < 0 || FD_ISSET(sockets.upstream, &errors))
                            throw std::runtime_error("Incomplete upstream observation socket error");
                        if (n == 0) {
                            upstreamClosed = true;
                        } else {
                            std::cerr << "Incomplete unexpected upstream extra byte; observation_ms="
                                      << elapsed(at) << '\n';
                            throw std::runtime_error(at > deadline
                                ? "Incomplete upstream extra-byte timing uncertain at deadline"
                                : "Incomplete unexpected upstream extra HTTP bytes");
                        }
                    }
                }
                std::cout << "Incomplete upstream extra-byte observation: PASS; observation_end_ms="
                          << elapsed(Clock::now()) << "; upstream_EOF="
                          << (upstreamClosed ? "OBSERVED" : "NOT REQUIRED") << '\n';

                if (!clientFrame || !sawClientBytes || !clientClosed) {
                    reportClient("Unknown", clientClosed ? "OBSERVED" : "NOT OBSERVED");
                    throw std::runtime_error("Incomplete client framing or EOF evidence missing");
                }
                const auto bodyReceived = clientWire.size() - clientFrame->bodyStart;
                const auto missing = clientFrame->bodyLength - bodyReceived;
                const bool sameFraming = clientFrame->status == 200 &&
                    clientFrame->usesContentLength &&
                    clientFrame->bodyStart == upstreamFrame->bodyStart &&
                    clientFrame->bodyLength == upstreamFrame->bodyLength;
                const bool samePrefix = clientWire.size() <= upstreamWire.size() &&
                    upstreamWire.compare(0, clientWire.size(), clientWire) == 0;
                reportClient(clientComplete == 0 ? "Incomplete" : "Complete",
                             "OBSERVED");
                std::cout << "Incomplete client prefix identity: "
                          << (samePrefix && sameFraming ? "PASS" : "FAIL") << '\n';
                if (clientComplete != 0 || missing != 1) {
                    relayKnownFailure = true;
                    throw std::runtime_error("Incomplete client expected exactly one missing body byte and zero completed responses");
                }
                if (!sameFraming || !samePrefix ||
                    clientWire.size() != upstreamWire.size() - 1) {
                    relayKnownFailure = true;
                    throw std::runtime_error("Incomplete client prefix content or framing mismatch");
                }
                if (forwardStart > forwardEnd || forwardEnd > shutdownAt ||
                    shutdownAt > lastByteAt || lastByteAt > eofAt || eofAt > deadline)
                    throw std::runtime_error("Incomplete client event order or deadline not proven");
                if (!verifyProcess())
                    throw std::runtime_error("Incomplete backend identity uncertain after EOF");
                std::cout << "Owned backend after reply: PASS; PID=" << child.dwProcessId
                          << "; listener_port=" << port << '\n';
                relayEvidence = true;
                return;
            }


            bool upstreamClosed = false;
            bool clientClosed = false;
            // Observe both response paths without requiring FIN for completion.
            // Any extra bytes observed within the original window invalidate
            // the framing. During the hold, client bytes invalidate separation.
            const auto observe = [&](Clock::time_point until, bool holding) {
                for (;;) {
                    const auto now = Clock::now();
                    if (now >= until) return;
                    fd_set available, errors;
                    FD_ZERO(&available);
                    FD_ZERO(&errors);
                    if (!upstreamClosed) {
                        FD_SET(sockets.upstream, &available);
                        FD_SET(sockets.upstream, &errors);
                    }
                    if (!clientClosed) {
                        FD_SET(sockets.client, &available);
                        FD_SET(sockets.client, &errors);
                    }
                    if (upstreamClosed && clientClosed) return;
                    auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        until - now).count();
                    if (us < 1) us = 1;
                    timeval timeout{};
                    timeout.tv_sec = static_cast<long>(us / 1000000);
                    timeout.tv_usec = static_cast<long>(us % 1000000);
                    const int rc = select(0, &available, nullptr, &errors, &timeout);
                    if (rc == SOCKET_ERROR)
                        throw std::runtime_error("Segmented extra-byte observation failed");
                    if (rc == 0) continue;
                    const auto inspect = [&](SOCKET s, bool& closed, bool isClient) {
                        if (closed) return;
                        if (FD_ISSET(s, &errors))
                            throw std::runtime_error("Segmented observation socket error");
                        if (!FD_ISSET(s, &available)) return;
                        char extra{};
                        const int n = recv(s, &extra, 1, 0);
                        const int error = n == SOCKET_ERROR ? WSAGetLastError() : 0;
                        if (n == SOCKET_ERROR && error == WSAEWOULDBLOCK) return;
                        if (n < 0)
                            throw std::runtime_error("Segmented observation receive failed");
                        if (n == 0) {
                            closed = true;
                            if (isClient && holding)
                                throw std::runtime_error("Segmented client closed before remainder");
                            return;
                        }
                        const auto extraAt = Clock::now();
                        std::cerr << "Unexpected observed byte on "
                                  << (isClient ? "client" : "upstream")
                                  << " response path; observation_ms=" << elapsed(extraAt)
                                  << '\n';
                        if (extraAt > deadline)
                            throw std::runtime_error("Segmented extra-byte timing uncertain at deadline");
                        throw std::runtime_error(isClient && holding
                            ? "Segmented separation not proven: bytes arrived before remainder"
                            : "Segmented unexpected extra HTTP bytes");
                    };
                    inspect(sockets.upstream, upstreamClosed, false);
                    inspect(sockets.client, clientClosed, true);
                }
            };

            const auto firstSendStart = Clock::now();
            sendAll(sockets.relayClient, std::string_view(upstreamWire).substr(0, cut));
            const auto firstSendEnd = Clock::now();

            std::string clientWire;
            std::optional<ReplyFrame> clientFrame;
            Clock::time_point prefixAt{};
            unsigned clientComplete = 0;
            while (clientWire.size() < cut) {
                receiveMore(sockets.client, clientWire, maxResponseBytes, prefixAt);
                clientComplete = updateFrame(clientWire, clientFrame);
            }
            if (!clientFrame || clientWire.size() != cut || clientComplete != 0 ||
                clientFrame->bodyStart != upstreamFrame->bodyStart ||
                clientFrame->bodyLength != upstreamFrame->bodyLength)
                throw std::runtime_error("Segmented separation not proven by client parser");
            if (clientWire != upstreamWire.substr(0, cut)) {
                relayKnownFailure = true;
                throw std::runtime_error("Segmented client prefix content mismatch");
            }

            const auto remaining = clientFrame->bodyStart + clientFrame->bodyLength -
                clientWire.size();
            std::cout << "Batch 1: sent_bytes=" << cut
                      << "; send_start_ms=" << elapsed(firstSendStart)
                      << "; send_end_ms=" << elapsed(firstSendEnd)
                      << "; received_bytes=" << clientWire.size()
                      << "; received_ms=" << elapsed(prefixAt)
                      << "; body_remaining=" << remaining
                      << "; completed_responses=" << clientComplete << '\n';

            // The client has actually consumed the first batch. This is the
            // internal acknowledgement; nothing is sent on the HTTP stream.
            const auto holdUntil = prefixAt + 350ms;
            if (holdUntil >= deadline)
                throw std::runtime_error("Segmented not enough time for the experimental delay");
            observe(holdUntil, true);

            const auto secondSendStart = Clock::now();
            if (secondSendStart < holdUntil)
                throw std::runtime_error("Segmented experimental delay not proven");
            sendAll(sockets.relayClient, std::string_view(upstreamWire).substr(cut));
            const auto secondSendEnd = Clock::now();

            Clock::time_point completedAt{};
            while (clientComplete == 0) {
                receiveMore(sockets.client, clientWire, maxResponseBytes, completedAt);
                clientComplete = updateFrame(clientWire, clientFrame);
            }
            std::cout << "Batch 2: sent_bytes=" << upstreamWire.size() - cut
                      << "; send_start_ms=" << elapsed(secondSendStart)
                      << "; send_end_ms=" << elapsed(secondSendEnd)
                      << "; received_bytes=" << clientWire.size() - cut
                      << "; received_ms=" << elapsed(completedAt)
                      << "; completed_responses=" << clientComplete
                      << "; actual_delay_ms=" << std::chrono::duration<double, std::milli>(
                          secondSendStart - prefixAt).count() << '\n';

            if (firstSendStart > firstSendEnd || firstSendEnd > prefixAt ||
                prefixAt >= secondSendStart || secondSendStart > secondSendEnd ||
                secondSendEnd > completedAt || completedAt > deadline ||
                clientComplete != 1 || !clientFrame->usesContentLength)
                throw std::runtime_error("Segmented event order or completion not proven");

            // Do not include this observation in the response completion time.
            observe(deadline, false);
            const auto observedUntil = Clock::now();
            std::cout << "Extra-byte observation: PASS; observation_end_ms="
                      << elapsed(observedUntil) << "; completion_ms="
                      << elapsed(completedAt) << '\n';
            if (!verifyProcess())
                throw std::runtime_error("Segmented backend identity uncertain after response");
            std::cout << "Owned backend after reply: PASS; PID=" << child.dwProcessId
                      << "; listener_port=" << port << '\n';

            const bool sameWire = clientWire == upstreamWire;
            const auto bodyBegin = clientWire.begin() +
                static_cast<std::ptrdiff_t>(clientFrame->bodyStart);
            const bool rawNul = std::find(bodyBegin, clientWire.end(), '\0') != clientWire.end();
            const auto body = rawNul
                ? nlohmann::json(nlohmann::json::value_t::discarded)
                : nlohmann::json::parse(bodyBegin, clientWire.end(), nullptr, false);
            const auto expected = nlohmann::json::parse(
                R"({"rooms":[{"id":"room-01","name":"Room 1"}]})");
            const bool jsonOk = !body.is_discarded() && body == expected;
            std::cout << "Segmented client HTTP=" << clientFrame->status
                      << "; response_bytes=" << clientWire.size()
                      << "; Content-Length=" << clientFrame->bodyLength
                      << "; received_body_bytes=" << clientWire.size() - clientFrame->bodyStart
                      << "; JSON=" << (jsonOk ? "PASS" : "FAIL")
                      << "; byte_identity=" << (sameWire ? "PASS" : "FAIL")
                      << "; elapsed_ms=" << elapsed(completedAt)
                      << "; completed_responses=" << clientComplete << '\n';
            if (!sameWire || !jsonOk || clientFrame->status != 200) {
                relayKnownFailure = true;
                throw std::runtime_error("Segmented complete response content mismatch");
            }
            relayEvidence = true;
        };

        const auto request = [&](const char *route,
                                 const nlohmann::json &expected,
                                 RequestResult &outcome,
                                 const char *method = "GET",
                                 const std::string &payload = "",
                                 int expectedStatus = 200) {
            outcome.started = true;
            SOCKET connection = INVALID_SOCKET;
            try {
                if (!ownsListener())
                    throw std::runtime_error("Listener ownership uncertain");
                connection = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                if (connection == INVALID_SOCKET)
                    throw std::runtime_error("Cannot create HTTP socket");
                u_long nonblocking = 1;
                if (ioctlsocket(connection, FIONBIO, &nonblocking) != 0) {
                    throw std::runtime_error("Cannot configure nonblocking HTTP socket");
                }
                const auto connectDeadline = Clock::now() + 2s;
                if (connect(connection, reinterpret_cast<const sockaddr*>(&address),
                            sizeof(address)) == SOCKET_ERROR) {
                    if (WSAGetLastError() != WSAEWOULDBLOCK) {
                        throw std::runtime_error("HTTP connection failed");
                    }
                    waitSocket(connection, true, connectDeadline);
                    int error = 0;
                    int size = sizeof(error);
                    if (getsockopt(connection, SOL_SOCKET, SO_ERROR,
                                   reinterpret_cast<char*>(&error), &size) != 0 || error != 0) {
                        throw std::runtime_error("HTTP connection failed");
                    }
                }
                bool owned = false;
                while (Clock::now() < connectDeadline) {
                    if (ownsConnection(connection) && ownsListener() &&
                        Clock::now() <= connectDeadline) {
                        owned = true;
                        break;
                    }
                    Sleep(10);
                }
                if (!owned)
                    throw std::runtime_error("Connected endpoint ownership uncertain");
                std::cout << method << " " << route
                          << " connected peer PID: "
                          << child.dwProcessId << '\n';

                std::string query = std::string(method) + " " + route +
                                    " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
                                    "\r\nAccept: application/json\r\nConnection: close\r\n";

                if (std::string_view(method) == "POST") {
                    query += "Content-Type: application/json\r\n";
                    query += "Content-Length: " +
                             std::to_string(payload.size()) + "\r\n";
                }

                query += "\r\n";
                query += payload;
                const auto start = Clock::now();
                const auto deadline = start + 2s;
                std::size_t sent = 0;
                while (sent < query.size()) {
                    waitSocket(connection, true, deadline);
                    const int n = send(connection, query.data() + sent,
                                       static_cast<int>(query.size() - sent), 0);
                    if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
                        continue;
                    if (n <= 0)
                        throw std::runtime_error("HTTP send failed");
                    sent += static_cast<std::size_t>(n);
                    outcome.sent = true;
                    if (Clock::now() > deadline)
                        throw std::runtime_error("HTTP deadline exceeded");
                }
                outcome.fullySent = true;
                std::string wire;
                std::optional<ReplyFrame> frame;
                char block[4096];
                while (true) {
                    if (!waitSocket(connection, false, deadline,
                                    completeHttp500 &&
                                        outcome.complete &&
                                        outcome.contentLengthVerified)) {
                        break;
                    }
                    // Read at most one byte beyond the cap to detect overflow.
                    const auto allowance = maxResponseBytes - outcome.bytes + 1;
                    const int capacity = static_cast<int>(
                        (std::min)(sizeof(block), allowance));
                    const int n = recv(connection, block, capacity, 0);
                    const int receiveError = n == SOCKET_ERROR ? WSAGetLastError() : 0;
                    const auto receivedAt = Clock::now();
                    if (n == SOCKET_ERROR && receiveError == WSAEWOULDBLOCK)
                        continue;
                    if (completeHttp500 && n == 0) {
                        if (receivedAt > deadline) {
                            throw std::runtime_error(
                                "HTTP deadline exceeded");
                        }

                        if (!frame ||
                            wire.size() != frame->bodyStart +
                                               frame->bodyLength) {
                            throw std::runtime_error(
                                "HTTP response incomplete");
                        }

                        outcome.status = frame->status;
                        outcome.contentLengthVerified = frame->usesContentLength;
                        outcome.complete = true;
                        break;
                    }

                    if (n <= 0) {
                        throw std::runtime_error(
                            "HTTP response incomplete or receive failed");
                    }
                    outcome.bytes += static_cast<std::size_t>(n);

                    if (completeHttp500 && outcome.complete) {
                        outcome.complete = false;
                        outcome.contentLengthVerified = false;

                        throw std::runtime_error(
                            "Unexpected extra HTTP bytes");
                    }

                    outcome.elapsedMs =
                        std::chrono::duration<double, std::milli>(
                            receivedAt - start)
                            .count();
                    if (receivedAt > deadline)
                        throw std::runtime_error("HTTP deadline exceeded");
                    if (outcome.bytes > maxResponseBytes) {
                        throw std::runtime_error("HTTP response size limit exceeded");
                    }
                    wire.append(block, static_cast<std::size_t>(n));
                    if (!frame) {
                        const auto headerEnd = wire.find("\r\n\r\n");
                        if (headerEnd != std::string::npos)
                            frame = parseFrame(wire, headerEnd);
                    }
                    if (!frame)
                        continue;
                    const auto total = frame->bodyStart + frame->bodyLength;
                    if (wire.size() > total)
                        throw std::runtime_error("Unexpected extra HTTP bytes");
                    if (wire.size() != total)
                        continue;
                    outcome.framedBytesReceived = true;
                    outcome.status = frame->status;

                    outcome.complete = true;

                    if (!completeHttp500) {
                        break;
                    }

                    outcome.contentLengthVerified = frame->usesContentLength;
                }
                if (!ownsListener())
                    throw std::runtime_error("Listener ownership uncertain after response");
                outcome.trusted = true;
                const auto bodyBegin =
                    wire.begin() + static_cast<std::ptrdiff_t>(frame->bodyStart);

                const bool containsRawNul =
                    completeHttp500 &&
                    std::find(bodyBegin, wire.end(), '\0') != wire.end();

                const auto body = containsRawNul
                                      ? nlohmann::json(nlohmann::json::value_t::discarded)
                                      : nlohmann::json::parse(bodyBegin, wire.end(), nullptr, false);
                if (completeHttp500 && expectedStatus == 500) {
                    outcome.jsonMatches =
                        body.is_object() &&
                        !body.contains("booking") &&
                        body.contains("error") &&
                        body["error"].is_object() &&
                        body["error"].contains("code") &&
                        body["error"]["code"] ==
                            "RESPONSE_SERIALIZATION_FAILED";
                } else {
                    outcome.jsonMatches =
                        !body.is_discarded() && body == expected;
                }

                outcome.passed =
                    outcome.status == expectedStatus &&
                    outcome.jsonMatches;

                outcome.reason = outcome.passed ? "verified" : (outcome.status != expectedStatus ? "unexpected HTTP status" : "unexpected JSON");
            } catch (const std::runtime_error& error) {
                outcome.trusted = false;
                outcome.reason = error.what();
            } catch (...) {
                outcome.trusted = false;
                outcome.reason = "unexpected HTTP client error";
            }
            if (connection != INVALID_SOCKET && closesocket(connection) != 0) {
                socketCleanupOk = false;
                outcome.trusted = false;
                outcome.passed = false;
                outcome.reason = "HTTP socket cleanup failed";
            }
        };

        if (relayMode) {
            runSegmented();
        } else {
            request("/api/rooms", nlohmann::json::parse(R"({"rooms":[{"id":"room-01","name":"Room 1"}]})"), roomsReply);
        }
        if (completeHttp500) {
            http500Reply.reason = "first GET did not pass";
            roomsAfter500Reply.reason = "POST did not pass";
            const auto verifyOwnedProcess = [&](const char *stage) {
                BOOL inJob = FALSE;

                const bool verified =
                    WaitForSingleObject(child.hProcess, 0) == WAIT_TIMEOUT &&
                    GetProcessId(child.hProcess) == child.dwProcessId &&
                    job != nullptr &&
                    IsProcessInJob(child.hProcess, job, &inJob) &&
                    inJob &&
                    ownsListener();

                std::cout << stage
                          << " - owned process identity: "
                          << (verified ? "PASS" : "INCONCLUSIVE")
                          << "; PID=" << child.dwProcessId << '\n';

                return verified;
            };

            if (roomsReply.complete &&
                roomsReply.trusted &&
                roomsReply.passed &&
                socketCleanupOk) {
                http500AliveBefore =
                    verifyOwnedProcess("Before POST");

                if (!http500AliveBefore) {
                    throw std::runtime_error(
                        "Pre-POST process identity uncertain");
                }
                const std::string payload = R"({
                    "requestId": "demo-003",
                    "roomId": "room-01",
                    "startsAt": "2027-01-01T09:00:00.000Z",
                    "endsAt": "2027-01-01T10:00:00.000Z",
                    "label": "Study session"
                })";

                request(
                    "/api/bookings",
                    nlohmann::json{},
                    http500Reply,
                    "POST",
                    payload,
                    500);

                http500AliveAfter =
                    verifyOwnedProcess("After POST");

                if (!http500AliveAfter) {
                    throw std::runtime_error(
                        "Post-response process identity uncertain");
                }

                if (http500Reply.complete &&
                    http500Reply.trusted &&
                    http500Reply.passed &&
                    socketCleanupOk) {

                    request(
                        "/api/rooms",
                        nlohmann::json::parse(
                            R"({"rooms":[{"id":"room-01","name":"Room 1"}]})"),
                        roomsAfter500Reply);
                }
            }
        } else if (!relayMode) {
            if (roomsReply.complete &&
                roomsReply.trusted &&
                socketCleanupOk) {

                request(
                    "/api/bookings",
                    nlohmann::json::parse(R"({"bookings":[]})"),
                    bookingsReply);
            } else {
                bookingsReply.reason =
                    "first request did not complete reliably";
            }
        }

        const DWORD preCleanupState = WaitForSingleObject(child.hProcess, 0);
        aliveBeforeCleanup = preCleanupState == WAIT_TIMEOUT;
        std::cout << (ownedProcessExit ? "Owned child alive before intentional exit: " :
                                        "Owned child alive before cleanup: ")
                  << (aliveBeforeCleanup ? "PASS" :
                      (ownedProcessExit && preCleanupState != WAIT_OBJECT_0 ?
                          "INCONCLUSIVE" : "FAIL")) << '\n';
        if (ownedProcessExit && preCleanupState == WAIT_OBJECT_0) {
            exitVerdict = ExitVerdict::Fail;
        } else if (ownedProcessExit && preCleanupState != WAIT_TIMEOUT) {
            exitVerdict = ExitVerdict::Inconclusive;
        }

        if (ownedProcessExit) {
            // Only the original CreateProcessW handle may be used for injection.
            // Healthy's cleanup path remains separate and uses exit code 99.
            const bool httpPassed = readinessConfirmed &&
                roomsReply.complete && roomsReply.trusted && roomsReply.passed &&
                bookingsReply.complete && bookingsReply.trusted && bookingsReply.passed &&
                socketCleanupOk;
            if (!httpPassed || !aliveBeforeCleanup) {
                std::cerr << "Intentional exit skipped: prerequisites not satisfied\n";
            } else {
                BOOL inJob = FALSE;
                const DWORD handlePid = GetProcessId(child.hProcess);
                if (handlePid == 0 || handlePid != child.dwProcessId ||
                    job == nullptr ||
                    !IsProcessInJob(child.hProcess, job, &inJob) || !inJob ||
                    !ownsListener()) {
                    exitVerdict = ExitVerdict::Inconclusive;
                    std::cerr << "Pre-exit identity: INCONCLUSIVE\n";
                } else {
                    processIdentityConfirmed = true;
                    std::cout << "Pre-exit identity: PASS; original handle PID="
                              << handlePid << "; Job Object membership=PASS\n";

                    // A signaled handle before injection is an early exit, not success.
                    const DWORD beforeExit = WaitForSingleObject(child.hProcess, 0);
                    if (beforeExit == WAIT_OBJECT_0) {
                        exitVerdict = ExitVerdict::Fail;
                        std::cerr << "Owned child exited before injection: FAIL\n";
                    } else if (beforeExit != WAIT_TIMEOUT) {
                        exitVerdict = ExitVerdict::Inconclusive;
                        std::cerr << "Pre-exit wait: INCONCLUSIVE; result="
                                  << beforeExit << '\n';
                    } else {
                        exitAttempted = true;
                        std::cout << "Intentional exit requested; expected_exit_code="
                                  << testExitCode << '\n';
                        const auto exitStart = Clock::now();
                        if (!TerminateProcess(child.hProcess, testExitCode)) {
                            const DWORD error = GetLastError();
                            const DWORD observed = WaitForSingleObject(child.hProcess, 0);
                            exitVerdict = observed == WAIT_OBJECT_0 ?
                                ExitVerdict::Fail : ExitVerdict::Inconclusive;
                            std::cerr << "Intentional exit request: " << verdictName(exitVerdict)
                                      << "; win32_error=" << error
                                      << "; subsequent_wait=" << observed << '\n';
                        } else {
                            std::cout << "Intentional exit request: PASS\n";
                            confirmationAttempted = true;
                            constexpr DWORD exitWaitMs = 5000;
                            const DWORD waitResult = WaitForSingleObject(child.hProcess, exitWaitMs);
                            const DWORD waitError = waitResult == WAIT_FAILED ? GetLastError() : 0;
                            const auto observedAt = Clock::now();
                            const double elapsedMs = std::chrono::duration<double, std::milli>(
                                observedAt - exitStart).count();
                            std::cout << "Exit confirmation wait result=" << waitResult
                                      << " (" << (waitResult == WAIT_OBJECT_0 ? "WAIT_OBJECT_0" :
                                          waitResult == WAIT_TIMEOUT ? "WAIT_TIMEOUT" :
                                          waitResult == WAIT_FAILED ? "WAIT_FAILED" : "UNEXPECTED") << ")"
                                      << "; timeout_ms=" << exitWaitMs
                                      << "; elapsed_ms=" << elapsedMs << '\n';
                            if (waitResult != WAIT_OBJECT_0) {
                                exitVerdict = ExitVerdict::Inconclusive;
                                std::cerr << "Intentional exit confirmation: INCONCLUSIVE; win32_error="
                                          << waitError << '\n';
                            } else {
                                DWORD actualExitCode = 0;
                                if (!GetExitCodeProcess(child.hProcess, &actualExitCode)) {
                                    const DWORD error = GetLastError();
                                    exitVerdict = ExitVerdict::Inconclusive;
                                    std::cerr << "GetExitCodeProcess: INCONCLUSIVE; win32_error="
                                              << error << '\n';
                                } else {
                                    std::cout << "Intentional exit code: " << actualExitCode
                                              << "; expected=" << testExitCode << '\n';
                                    exitVerdict = actualExitCode == testExitCode ?
                                        ExitVerdict::Pass : ExitVerdict::Fail;
                                }
                            }
                        }
                    }
                }
            }
        }

    } catch (const std::exception &error) {
        std::cerr << "RS09 error: " << error.what() << '\n';
    } catch (...) {
        std::cerr << "Unexpected RS09 error\n";
    }
    if (!readinessConfirmed) {
        std::cerr << "READY_INCONCLUSIVE\n";
    }

    if (ownedProcessExit) {
        // Check for a premature exit even if setup or HTTP threw an exception.
        // Never use the cleanup wait to promote this scenario to PASS.
        if (!exitAttempted && child.hProcess != nullptr) {
            const DWORD state = WaitForSingleObject(child.hProcess, 0);
            if (state == WAIT_OBJECT_0) {
                exitVerdict = ExitVerdict::Fail;
                DWORD earlyCode = 0;
                std::cerr << "Early owned child exit: FAIL";
                if (GetExitCodeProcess(child.hProcess, &earlyCode)) {
                    std::cerr << "; exit_code=" << earlyCode;
                }
                std::cerr << '\n';
            } else if (state != WAIT_TIMEOUT && exitVerdict != ExitVerdict::Fail) {
                exitVerdict = ExitVerdict::Inconclusive;
                std::cerr << "Pre-cleanup process state: INCONCLUSIVE\n";
            }
        }
        if (!exitAttempted) std::cout << "Intentional exit request: NOT RUN\n";
        if (!confirmationAttempted) {
            std::cout << "Intentional exit confirmation wait: NOT RUN\n";
        }
        if (!processIdentityConfirmed) {
            std::cout << "Pre-exit identity not confirmed\n";
        }
        std::cout << "Intentional exit evidence before cleanup: "
                  << verdictName(exitVerdict) << '\n';
    }

    const auto report = [ownedProcessExit, completeHttp500](
                            const char *route,
                            const RequestResult &r,
                            const char *method = "GET") {
        const bool started = completeHttp500 ? r.started : r.sent;
        const char *verdict = !started ? "NOT RUN" : (!r.complete || !r.trusted ? ((ownedProcessExit || completeHttp500) ? "INCONCLUSIVE" : "Unknown") : (r.passed ? "PASS" : "FAIL"));
        std::cout << method << " " << route << ": " << verdict
                  << " (" << r.reason << ")";
        if (r.sent) {
            if (r.status != 0)
                std::cout << "; HTTP " << r.status;
            std::cout << "; JSON=" << (r.trusted ? (r.jsonMatches ? "PASS" : "FAIL") : "NOT VERIFIED")
                      << "; received_bytes=" << r.bytes;
            if (r.complete)
                std::cout << "; elapsed_ms=" << r.elapsedMs;
            else if (r.bytes != 0)
                std::cout << "; partial_elapsed_ms=" << r.elapsedMs;
        }
        if (completeHttp500) {
            const bool receiveEnded =
                r.reason == "Socket deadline exceeded" ||
                r.reason == "HTTP response incomplete";

            const char *classification = "Unknown";

            if (!r.started) {
                classification = "NOT RUN";
            } else if (r.complete && r.trusted) {
                classification =
                    r.status == 500 && r.contentLengthVerified ? "Complete HTTP 500" : "Complete HTTP Response";
            } else if (r.fullySent && receiveEnded) {
                if (r.bytes == 0) {
                    classification = "No Response";
                } else if (!r.framedBytesReceived) {
                    classification = "Incomplete Response";
                }
            }

            std::cout << "; classification=" << classification
                      << "; fully_sent="
                      << (r.fullySent ? "YES" : "NO");
            std::cout << "; Content-Length="
                      << (!r.started ? "NOT RUN" : (r.contentLengthVerified && r.trusted ? "PASS" : "NOT VERIFIED"));
        }
        std::cout << '\n';
    };
    if (relayMode) {
        std::cout << relayLabel << " evidence before process cleanup: "
                  << (relayEvidence ? "PASS" :
                      (relayKnownFailure ? "FAIL" : "INCONCLUSIVE")) << '\n';
    } else if (completeHttp500) {
        std::cout << "Request 1 - Before HTTP 500\n";
        report("/api/rooms", roomsReply);

        std::cout << "Request 2 - Expected HTTP 500\n";
        report("/api/bookings", http500Reply, "POST");

        std::cout << "Request 3 - After HTTP 500\n";
        report("/api/rooms", roomsAfter500Reply);
    } else {
        report("/api/rooms", roomsReply);
        report("/api/bookings", bookingsReply);
    }

    if (winsockStarted && WSACleanup() != 0) socketCleanupOk = false;
    std::cout << "Socket cleanup: " << (!winsockStarted ? "NOT RUN" : (socketCleanupOk ? "PASS" : "FAIL")) << '\n';

    const bool hasProcessResources =
        child.hProcess != nullptr || child.hThread != nullptr ||
        job != nullptr;

    bool processExited = true;

    if (child.hProcess != nullptr) {
        const DWORD cleanupEntryState =
            WaitForSingleObject(child.hProcess, 0);

        if (relayMode) {
            relayAliveAtCleanup = cleanupEntryState == WAIT_TIMEOUT;
            if ((incompleteResponse || silentNoResponse) && relayAliveAtCleanup) {
                BOOL inJob = FALSE;
                relayAliveAtCleanup = GetProcessId(child.hProcess) == child.dwProcessId &&
                    job != nullptr && IsProcessInJob(child.hProcess, job, &inJob) && inJob;
            }
            if (cleanupEntryState == WAIT_OBJECT_0) relayKnownFailure = true;
            std::cout << relayLabel << " owned process before cleanup: "
                      << (relayAliveAtCleanup ? "PASS" :
                          (cleanupEntryState == WAIT_OBJECT_0 ? "FAIL" : "INCONCLUSIVE"))
                      << '\n';
        }

        if (completeHttp500) {
            http500UnexpectedExit =
                cleanupEntryState == WAIT_OBJECT_0;

            http500AliveAtCleanup =
                cleanupEntryState == WAIT_TIMEOUT;

            std::cout << "Owned process before cleanup: "
                      << (http500UnexpectedExit ? "FAIL" : (http500AliveAtCleanup ? "PASS" : "INCONCLUSIVE"))
                      << '\n';
        }

        if (cleanupEntryState != WAIT_OBJECT_0) {
            if (!TerminateProcess(child.hProcess, 99)) {
                processCleanupOk = false;

                if (completeHttp500 &&
                    WaitForSingleObject(child.hProcess, 0) == WAIT_OBJECT_0) {

                    http500UnexpectedExit = true;

                    std::cerr
                        << "Unexpected process exit: FAIL\n";
                }
            }
        }

        processExited =
            WaitForSingleObject(child.hProcess, 5000)
                == WAIT_OBJECT_0;

        if (processExited) {
            std::cout << "Owned child exit confirmed: PASS\n";
            if (relayMode && relayAliveAtCleanup) {
                DWORD cleanupExitCode = 0;
                if (GetExitCodeProcess(child.hProcess, &cleanupExitCode)) {
                    relayCleanupExitCodeVerified = cleanupExitCode == 99;
                    if (!relayCleanupExitCodeVerified) relayKnownFailure = true;
                    std::cout << relayLabel << " cleanup exit code: " << cleanupExitCode
                              << "; expected=99; "
                              << (relayCleanupExitCodeVerified ? "PASS" : "FAIL") << '\n';
                } else {
                    std::cerr << relayLabel << " cleanup exit code: INCONCLUSIVE\n";
                }
            }
            if (completeHttp500 &&
                http500AliveAtCleanup &&
                !http500UnexpectedExit) {

                DWORD cleanupExitCode = 0;

                if (!GetExitCodeProcess(
                        child.hProcess, &cleanupExitCode)) {

                    std::cerr
                        << "Cleanup exit code: INCONCLUSIVE\n";
                } else {
                    http500CleanupExitCodeVerified =
                        cleanupExitCode == 99;

                    if (!http500CleanupExitCodeVerified) {
                        http500UnexpectedExit = true;
                    }

                    std::cout
                        << "Cleanup exit code: "
                        << cleanupExitCode
                        << "; expected=99; "
                        << (http500CleanupExitCodeVerified ? "PASS" : "FAIL")
                        << '\n';
                }
            }
        } else {
            std::cerr << "Owned child exit confirmation: FAIL\n";
            processCleanupOk = false;
        }
    }

    if (child.hThread != nullptr) {
        if (!CloseHandle(child.hThread)) {
            processCleanupOk = false;
        }
    }

    if (child.hProcess != nullptr) {
        if (!CloseHandle(child.hProcess)) {
            processCleanupOk = false;
        }
    }

    if (job != nullptr) {
        if (!CloseHandle(job)) {
            processCleanupOk = false;
        }
    }

    if (!processCleanupOk) {
        std::cerr << "Process cleanup: FAIL\n";
    } else if (hasProcessResources) {
        std::cout << "Process cleanup: PASS\n";
    } else {
        std::cout << "Process cleanup: NOT RUN\n";
    }

    if (!processExited) {
        std::cerr << "Database retained: process exit uncertain\n";
        if (relayMode) {
            std::cerr << relayTitle << ": "
                      << (relayKnownFailure || !socketCleanupOk ? "FAIL" : "INCONCLUSIVE")
                      << '\n';
        }
        if (completeHttp500) {
            const bool knownFailure =
                http500UnexpectedExit ||
                !socketCleanupOk ||
                (roomsReply.complete &&
                 roomsReply.trusted && !roomsReply.passed) ||
                (http500Reply.complete &&
                 http500Reply.trusted && !http500Reply.passed) ||
                (roomsAfter500Reply.complete &&
                 roomsAfter500Reply.trusted &&
                 !roomsAfter500Reply.passed);

            std::cerr << "RS09 Complete HTTP 500: "
                      << (knownFailure ? "FAIL" : "INCONCLUSIVE")
                      << '\n';
        }
        if (ownedProcessExit) {
            std::cerr << "RS09 Owned Fixture Process Exit: "
                      << (exitVerdict == ExitVerdict::Fail ? "FAIL" : "INCONCLUSIVE") << '\n';
        }
        return 1;
    }
    if (completeHttp500) {
        if (http500SeededBooking && processExited &&
            ownsDatabaseFiles) {
            try {
                SqliteBookingRepository reopened({(root / "booking.db").u8string(),
                                                  2000ms,
                                                  SqliteOpenMode::OpenExisting});

                const auto result = reopened.snapshot();

                const auto *snapshot =
                    std::get_if<BookingSnapshot>(&result);

                if (!snapshot) {
                    std::cerr
                        << "Post-test database snapshot: INCONCLUSIVE\n";
                } else {
                    std::cout << "Final booking count: "
                              << snapshot->bookings.size() << '\n';

                    if (snapshot->bookings.size() != 1) {
                        http500DatabaseMismatch = true;
                    } else {
                        const auto &actual =
                            snapshot->bookings.front();

                        const auto &expected =
                            *http500SeededBooking;

                        http500DatabaseVerified =
                            actual.id == expected.id &&
                            actual.roomId == expected.roomId &&
                            actual.interval.start ==
                                expected.interval.start &&
                            actual.interval.end ==
                                expected.interval.end &&
                            actual.syntheticLabel ==
                                expected.syntheticLabel &&
                            actual.createdAt == expected.createdAt &&
                            actual.version == expected.version;

                        http500DatabaseMismatch =
                            !http500DatabaseVerified;
                    }

                    std::cout
                        << "Post-test booking verification: "
                        << (http500DatabaseVerified ? "PASS" : "FAIL")
                        << '\n';
                }
            } catch (...) {
                std::cerr
                    << "Post-test database verification: INCONCLUSIVE\n";
            }
        } else {
            std::cout
                << "Post-test database verification: NOT RUN\n";
        }
    }
    if (relayMode) {
        if (relayInitialDbVerified && processExited && ownsDatabaseFiles) {
            try {
                SqliteBookingRepository reopened({(root / "booking.db").u8string(),
                                                  2000ms, SqliteOpenMode::OpenExisting});
                const auto roomsResult = reopened.listRooms();
                const auto snapshotResult = reopened.snapshot();
                const auto* rooms = std::get_if<std::vector<Room>>(&roomsResult);
                const auto* snapshot = std::get_if<BookingSnapshot>(&snapshotResult);
                const bool roomsMatch = rooms && rooms->size() == 1 &&
                    rooms->front().id == "room-01" && rooms->front().name == "Room 1";
                const bool bookingsMatch = snapshot && snapshot->bookings.empty();
                if ((rooms && !roomsMatch) || (snapshot && !bookingsMatch))
                    relayKnownFailure = true;
                relayDbVerified = roomsMatch && bookingsMatch;
                if (rooms) std::cout << "Final room count: " << rooms->size() << '\n';
                if (snapshot) std::cout << "Final booking count: "
                                        << snapshot->bookings.size() << '\n';
                std::cout << relayLabel << " post-test room verification: "
                          << (!rooms ? "INCONCLUSIVE" : (roomsMatch ? "PASS" : "FAIL"))
                          << '\n';
                std::cout << relayLabel << " post-test booking verification: "
                          << (!snapshot ? "INCONCLUSIVE" : (bookingsMatch ? "PASS" : "FAIL"))
                          << '\n';
            } catch (...) {
                std::cerr << relayLabel << " post-test database verification: INCONCLUSIVE\n";
            }
        } else {
            std::cout << relayLabel << " post-test database verification: NOT RUN\n";
        }
    }
    if (ownsDatabaseFiles) {
        bool cleanupOk = true;

        for (const auto* name : databaseFiles) {
            const auto file = root / name;
            std::error_code ec;

            const auto status = fs::symlink_status(file, ec);

            if (ec == std::errc::no_such_file_or_directory) {
                continue;
            }

            if (ec) {
                cleanupOk = false;
                continue;
            }

            if (!fs::exists(status)) {
                continue;
            }

            if (!fs::is_regular_file(status)) {
                cleanupOk = false;
                continue;
            }

            if (!fs::remove(file, ec) || ec) {
                cleanupOk = false;
            }
        }

        if (!cleanupOk) {
            std::cerr << "Database file cleanup: FAIL\n";
            if (relayMode) std::cerr << relayTitle << ": FAIL\n";
            if (completeHttp500) {
                std::cerr << "RS09 Complete HTTP 500: FAIL\n";
            }
            if (ownedProcessExit) std::cerr << "RS09 Owned Fixture Process Exit: FAIL\n";
            return 1;
        }

        std::cout << "Database file cleanup: PASS\n";
    }

    if (ownsDirectory) {
        std::error_code ec;

        if (!fs::remove(root, ec) || ec) {
            std::cerr << "Temporary directory cleanup: FAIL\n";
            if (relayMode) std::cerr << relayTitle << ": FAIL\n";
            if (completeHttp500) {
                std::cerr << "RS09 Complete HTTP 500: FAIL\n";
            }
            if (ownedProcessExit) std::cerr << "RS09 Owned Fixture Process Exit: FAIL\n";
            return 1;
        }

        const bool remains = fs::exists(root, ec);

        if (ec || remains) {
            std::cerr << "Directory removal verification: FAIL\n";
            if (relayMode) std::cerr << relayTitle << ": FAIL\n";
            if (completeHttp500) {
                std::cerr << "RS09 Complete HTTP 500: FAIL\n";
            }
            if (ownedProcessExit) std::cerr << "RS09 Owned Fixture Process Exit: FAIL\n";
            return 1;
        }

        std::cout << "Temporary directory cleanup: PASS\n";
    }
    if (relayMode) {
        const bool passed = readinessConfirmed && relayInitialDbVerified &&
            relayEvidence && !relayKnownFailure && aliveBeforeCleanup &&
            relayAliveAtCleanup && relayCleanupExitCodeVerified &&
            relayDbVerified && socketCleanupOk && processCleanupOk &&
            processExited && ownsDirectory && ownsDatabaseFiles;
        const bool failed = relayKnownFailure || !socketCleanupOk || !processCleanupOk;
        std::cout << relayTitle << ": "
                  << (passed ? "PASS" : (failed ? "FAIL" : "INCONCLUSIVE")) << '\n';
        return passed ? 0 : 1;
    }
    if (completeHttp500) {
        const auto requestPassed = [](const RequestResult &r) {
            return r.started &&
                   r.sent &&
                   r.fullySent &&
                   r.framedBytesReceived &&
                   r.complete &&
                   r.trusted &&
                   r.contentLengthVerified &&
                   r.jsonMatches &&
                   r.passed &&
                   r.bytes <= 40960 &&
                   r.elapsedMs <= 2000.0;
        };

        const auto knownHttpFailure = [](const RequestResult &r) {
            return r.complete && r.trusted && !r.passed;
        };

        const bool passed =
            readinessConfirmed &&
            http500SeededBooking.has_value() &&
            requestPassed(roomsReply) &&
            requestPassed(http500Reply) &&
            requestPassed(roomsAfter500Reply) &&
            http500AliveBefore &&
            http500AliveAfter &&
            aliveBeforeCleanup &&
            http500AliveAtCleanup &&
            http500CleanupExitCodeVerified &&
            !http500UnexpectedExit &&
            http500DatabaseVerified &&
            !http500DatabaseMismatch &&
            socketCleanupOk &&
            processCleanupOk &&
            processExited &&
            ownsDirectory &&
            ownsDatabaseFiles;

        if (passed) {
            std::cout << "RS09 Complete HTTP 500: PASS\n";
            return 0;
        }

        const bool failed =
            http500UnexpectedExit ||
            http500DatabaseMismatch ||
            knownHttpFailure(roomsReply) ||
            knownHttpFailure(http500Reply) ||
            knownHttpFailure(roomsAfter500Reply) ||
            !socketCleanupOk ||
            !processCleanupOk;

        std::cerr << "RS09 Complete HTTP 500: "
                  << (failed ? "FAIL" : "INCONCLUSIVE")
                  << '\n';

        return 1;
    }
    const bool healthyChecksPassed =
        readinessConfirmed && roomsReply.complete && roomsReply.trusted && roomsReply.passed &&
        bookingsReply.complete && bookingsReply.trusted && bookingsReply.passed &&
        aliveBeforeCleanup && processCleanupOk && socketCleanupOk &&
        processExited && ownsDirectory && ownsDatabaseFiles;

    if (ownedProcessExit) {
        const bool knownHttpFailure =
            (roomsReply.complete && roomsReply.trusted && !roomsReply.passed) ||
            (bookingsReply.complete && bookingsReply.trusted && !bookingsReply.passed);
        if (healthyChecksPassed && processIdentityConfirmed &&
            exitVerdict == ExitVerdict::Pass) {
            std::cout << "RS09 Owned Fixture Process Exit: PASS\n";
            return 0;
        }
        const bool failed = exitVerdict == ExitVerdict::Fail || knownHttpFailure ||
            (exitVerdict == ExitVerdict::Pass && (!processCleanupOk || !socketCleanupOk));
        std::cerr << "RS09 Owned Fixture Process Exit: "
                  << (failed ? "FAIL" : "INCONCLUSIVE") << '\n';
        return 1;
    }

    if (healthyChecksPassed) {
        std::cout << "RS09 Healthy fixture: PASS\n";
        return 0;
    }
    std::cerr << "RS09 Healthy fixture: FAIL or INCONCLUSIVE\n";
    return 1;
}