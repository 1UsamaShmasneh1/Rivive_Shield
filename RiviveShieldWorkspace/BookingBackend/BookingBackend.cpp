#include <iostream>
#include <algorithm>
#include <fstream>
#include <memory>
#include <filesystem>
#include <sqlite3.h>
#include <httplib.h>
#include "../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp"
#include <nlohmann/json.hpp>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <locale>

#ifndef RS08_HTTP_TESTS
#include <charconv>
#include <chrono>
#include <exception>
#include <filesystem>
#include <string_view>
#include <system_error>

int main(int argc, char** argv)
{
    using namespace rivive::p3_draft;

    if (argc != 3) {
        std::cerr << "Usage: BookingBackend.exe <absolute-existing-db-path> <loopback-port>\n";
        return 2;
    }

    const std::string_view portText(argv[2]);
    unsigned int port = 0;
    const auto parsed = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != portText.data() + portText.size() ||
        port == 0 || port > 65535) {
        std::cerr << "Invalid loopback port.\n";
        return 2;
    }

    try {
        const auto path = std::filesystem::path(argv[1]);
        if (!path.is_absolute() || !std::filesystem::is_regular_file(path)) {
            std::cerr << "Booking database must be an existing file at an absolute path.\n";
            return 2;
        }

        SqliteBookingRepository repository({
            path.u8string(), std::chrono::milliseconds{500}, SqliteOpenMode::OpenExisting
        });
        BookingService service(repository, [] {
            return std::chrono::time_point_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now());
        });
        BookingHttpServer server(service, {
            "127.0.0.1", static_cast<std::uint16_t>(port),
            (std::filesystem::canonical(argv[0]).parent_path() / "web").u8string(), 8192, std::chrono::milliseconds{5000}
        });
        const auto result = server.run();
        if (!std::holds_alternative<std::monostate>(result)) {
            std::cerr << "Booking HTTP server could not start on loopback.\n";
            return 1;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Booking backend startup failed: " << error.what() << '\n';
        return 1;
    }
}
#endif

namespace rivive::p3_draft
{
    bool BookingService::overlaps(
        const TimeRange& first,
        const TimeRange& second)
    {
        return first.start < second.end &&
            second.start < first.end;
    }

    Status BookingService::validate(const BookingRequest& request)
    {
        if (request.id.empty() || request.roomId.empty())
        {
            return Error{
                ErrorCode::InvalidArgument,
                "Booking ID and Room ID cannot be empty."
            };
        }

        if (request.interval.start >= request.interval.end)
        {
            return Error{
                ErrorCode::InvalidArgument,
                "Start time must be before end time."
            };
        }

        // Validate UTF-8 and limit each string to 128 Unicode scalars.
        const auto validText = [](const std::string& text) -> bool
            {
                std::size_t count = 0;

                for (std::size_t i = 0; i < text.size();)
                {
                    const unsigned char first =
                        static_cast<unsigned char>(text[i]);

                    std::size_t width = 0;

                    if (first <= 0x7F)
                        width = 1;
                    else if (first >= 0xC2 && first <= 0xDF)
                        width = 2;
                    else if (first >= 0xE0 && first <= 0xEF)
                        width = 3;
                    else if (first >= 0xF0 && first <= 0xF4)
                        width = 4;
                    else
                        return false;

                    if (text.size() - i < width)
                        return false;

                    for (std::size_t j = 1; j < width; ++j)
                    {
                        const unsigned char byte =
                            static_cast<unsigned char>(text[i + j]);

                        if ((byte & 0xC0) != 0x80)
                            return false;
                    }

                    if (width > 1)
                    {
                        const unsigned char second =
                            static_cast<unsigned char>(text[i + 1]);

                        if (width == 3 &&
                            ((first == 0xE0 && second < 0xA0) ||
                                (first == 0xED && second > 0x9F)))
                            return false;

                        if (width == 4 &&
                            ((first == 0xF0 && second < 0x90) ||
                                (first == 0xF4 && second > 0x8F)))
                            return false;
                    }

                    ++count;

                    if (count > 128)
                        return false;

                    i += width;
                }

                return true;
            };

        if (!validText(request.id) ||
            !validText(request.roomId) ||
            !validText(request.syntheticLabel))
        {
            return Error{
                ErrorCode::InvalidArgument,
                "Invalid Unicode or text exceeds 128 characters."
            };
        }

        return std::monostate{};
    }

    BookingService::BookingService(
        BookingRepository& repository,
        Now now)
        : repository_(repository),
        now_(std::move(now))
    {
    }

    Result<std::vector<Room>> BookingService::listRooms() const
    {
        return repository_.listRooms();
    }

    Result<BookingSnapshot> BookingService::listBookings() const
    {
        return repository_.snapshot();
    }

    Result<BookingCreateResult> BookingService::createBooking(
        const BookingRequest& request)
    {
        Status validation = validate(request);

        if (const auto* error = std::get_if<Error>(&validation))
        {
            return *error;
        }

        return repository_.createIfAvailable(request, now_());
    }

    BookingHttpServer::BookingHttpServer(
        BookingService& service,
        HttpServerConfiguration configuration)
        : service_(service),
        configuration_(std::move(configuration)),
        server_(new httplib::Server())
    {
    }

    BookingHttpServer::~BookingHttpServer()
    {
        delete server_;
    }

    void BookingHttpServer::requestStop()
    {
        server_->stop();
    }

    Status BookingHttpServer::run()
    {
        if (configuration_.bindAddress != "127.0.0.1" ||
            configuration_.port == 0)
        {
            return Error{
                ErrorCode::InvalidArgument,
                "Invalid local HTTP server configuration."
            };
        }

        if (configuration_.maxRequestBytes != 8192)
        {
            return Error{
                ErrorCode::InvalidArgument,
                "Booking request limit must be 8192 bytes."
            };
        }

        server_->set_payload_max_length(
            configuration_.maxRequestBytes);

        // Keep only a fully consumed, explicitly persistent HTTP/1.1 booking
        // request eligible for serial reuse after a temporary store failure.
        // Leave cpp-httplib's close policy intact for framing and parsing errors.
        server_->set_post_routing_handler([](const httplib::Request& req, httplib::Response& res) {
            if (res.status != 503 || req.version != "HTTP/1.1" || req.method != "POST" ||
                req.path != "/api/bookings" || req.body.empty() || req.body.size() > 8192 ||
                req.get_header_value_count("Connection") != 1 ||
                req.get_header_value("Connection") != "keep-alive" ||
                req.get_header_value_count("Content-Length") != 1 ||
                req.get_header_value("Content-Length") != std::to_string(req.body.size()) ||
                req.has_header("Expect") || req.has_header("Transfer-Encoding") ||
                req.has_header("Content-Encoding") || req.has_header("Upgrade") ||
                res.body.find("\"code\":\"STORAGE_UNAVAILABLE\"") == std::string::npos) return;
            res.headers.erase("Connection");
            res.set_header("Connection", "keep-alive");
        });
        server_->set_tcp_nodelay(true);
        server_->set_error_handler(
            [](const httplib::Request&, httplib::Response& response)
            {
                if (response.status == 413)
                {
                    response.set_content(
                        R"({"error":{"code":"REQUEST_TOO_LARGE","message":"Request body exceeds the 8192-byte limit."}})",
                        "application/json"
                    );
                }
            }
        );

        if (configuration_.requestTimeout <=
            std::chrono::milliseconds::zero())
        {
            return Error{
                ErrorCode::InvalidArgument,
                "HTTP timeout must be positive."
            };
        }

        server_->set_read_timeout(
            configuration_.requestTimeout);

        server_->set_write_timeout(
            configuration_.requestTimeout);

        // Only these assets are public. Never mount the executable or database directory.
        if (!configuration_.staticAssetRoot.empty()) {
            const auto root = std::filesystem::u8path(configuration_.staticAssetRoot);
            const auto asset = [&](const char* route, const char* name, const char* type) {
                std::ifstream input(root / name, std::ios::binary | std::ios::ate);
                if (!input || input.tellg() <= 0 || input.tellg() > 1024 * 1024) return false;
                std::string bytes(static_cast<std::size_t>(input.tellg()), char{});
                input.seekg(0);
                if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return false;
                auto body = std::make_shared<const std::string>(std::move(bytes));
                server_->Get(route, [body, type](const httplib::Request&, httplib::Response& res) {
                    res.set_header("Cache-Control", "no-store");
                    res.set_header("X-Content-Type-Options", "nosniff");
                    res.set_header("Content-Security-Policy", "default-src 'self'; base-uri 'none'; frame-ancestors 'none'");
                    // Use fixed-length serial pieces. Never send the whole bundle
                    // as one giant Windows loopback segment.
                    res.set_content_provider(body->size(), type,
                        [body](std::size_t offset, std::size_t length, httplib::DataSink& sink) {
                            if (offset >= body->size() || length > body->size() - offset) return false;
                            return sink.write(body->data() + offset, (std::min)(length, std::size_t{8192}));
                        });
                });
                return true;
            };
            if (!asset("/", "index.html", "text/html; charset=utf-8") ||
                !asset("/client[.]js", "client.js", "text/javascript; charset=utf-8") ||
                !asset("/style[.]css", "style.css", "text/css; charset=utf-8"))
                return Error{ErrorCode::NotFound, "Missing packaged React assets."};
        }

        Status routesStatus = registerRoutes();

        if (const auto* error = std::get_if<Error>(&routesStatus))
        {
            return *error;
        }

        if (!server_->listen(
            configuration_.bindAddress,
            configuration_.port))
        {
            return Error{
                ErrorCode::InternalError,
                "Failed to start HTTP server."
            };
        }

        return std::monostate{};
    }


    Status BookingHttpServer::registerRoutes()
    {

        const auto toUtcString = [](UtcTime value) -> std::string
            {
                const std::int64_t totalMs =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        value.time_since_epoch()).count();

                std::int64_t days = totalMs / 86400000LL;
                std::int64_t remaining = totalMs % 86400000LL;

                if (remaining < 0)
                {
                    --days;
                    remaining += 86400000LL;
                }

                const std::int64_t z = days + 719468;
                const std::int64_t era =
                    (z >= 0 ? z : z - 146096) / 146097;

                const std::int64_t doe = z - era * 146097;

                const std::int64_t yoe =
                    (doe - doe / 1460 + doe / 36524 -
                        doe / 146096) / 365;

                std::int64_t year = yoe + era * 400;

                const std::int64_t doy =
                    doe - (365 * yoe + yoe / 4 - yoe / 100);

                const std::int64_t mp = (5 * doy + 2) / 153;
                const std::int64_t day =
                    doy - (153 * mp + 2) / 5 + 1;

                const std::int64_t month =
                    mp + (mp < 10 ? 3 : -9);

                year += (month <= 2);

                if (year < 0 || year > 9999)
                    return {};

                const auto hour = remaining / 3600000;
                const auto minute = (remaining / 60000) % 60;
                const auto second = (remaining / 1000) % 60;
                const auto millisecond = remaining % 1000;

                std::ostringstream output;
                output.imbue(std::locale::classic());

                output << std::setfill('0')
                    << std::setw(4) << year << '-'
                    << std::setw(2) << month << '-'
                    << std::setw(2) << day << 'T'
                    << std::setw(2) << hour << ':'
                    << std::setw(2) << minute << ':'
                    << std::setw(2) << second << '.'
                    << std::setw(3) << millisecond << 'Z';

                return output.str();
            };

        server_->Get("/api/rooms",
            [this](const httplib::Request&, httplib::Response& res)
            {
                auto result = service_.listRooms();

                if (const auto* rooms =
                    std::get_if<std::vector<Room>>(&result))
                {
                    nlohmann::json roomList = nlohmann::json::array();

                    for (const Room& room : *rooms)
                    {
                        roomList.push_back({
                            { "id", room.id },
                            { "name", room.name }
                            });
                    }

                    nlohmann::json response = {
                        { "rooms", roomList }
                    };

                    res.status = 200;
                    res.set_content(response.dump(), "application/json");
                    return;
                }

                nlohmann::json errorResponse = {
                    { "error",{
                        { "code", "STORAGE_UNAVAILABLE" },
                        { "message", "Unable to load rooms." }
                    } }
                };

                res.status = 503;
                res.set_content(errorResponse.dump(), "application/json");
            });

        server_->Get("/api/bookings",
            [this, toUtcString](
                const httplib::Request&,
                httplib::Response& res)
            {
                auto result = service_.listBookings();

                if (const auto* snapshot =
                    std::get_if<BookingSnapshot>(&result))
                {
                    nlohmann::json bookingList =
                        nlohmann::json::array();

                    for (const Booking& booking : snapshot->bookings)
                    {
                        const std::string startsAt =
                            toUtcString(booking.interval.start);

                        const std::string endsAt =
                            toUtcString(booking.interval.end);

                        const std::string createdAt =
                            toUtcString(booking.createdAt);

                        if (startsAt.empty() ||
                            endsAt.empty() ||
                            createdAt.empty())
                        {
                            res.status = 503;
                            res.set_content(
                                R"({"error":{"code":"STORAGE_UNAVAILABLE","message":"Unable to prepare bookings."}})",
                                "application/json");
                            return;
                        }

                        bookingList.push_back({
                            { "id", booking.id },
                            { "roomId", booking.roomId },
                            { "startsAt", startsAt },
                            { "endsAt", endsAt },
                            { "label", booking.syntheticLabel },
                            { "createdAt", createdAt }
                            });
                    }

                    nlohmann::json response = {
                        { "bookings", bookingList }
                    };

                    res.status = 200;
                    res.set_content(
                        response.dump(), "application/json");
                    return;
                }

                res.status = 503;
                res.set_content(
                    R"({"error":{"code":"STORAGE_UNAVAILABLE","message":"Unable to load bookings."}})",
                    "application/json");
            });

        server_->Post("/api/bookings",
            [this, toUtcString](const httplib::Request& req, httplib::Response& res)
            {
                if (req.body.size() > 8192)
                {
                    res.status = 413;
                    res.set_content(
                        R"({"error":{"code":"REQUEST_TOO_LARGE","message":"Request body exceeds 8192 bytes."}})",
                        "application/json"
                    );
                    return;
                }

                auto body = nlohmann::json::parse(
                    req.body, nullptr, false);

                if (!body.is_object())
                {
                    res.status = 400;
                    res.set_content(
                        R"({"error":{"code":"INVALID_REQUEST","message":"Invalid JSON request."}})",
                        "application/json"
                    );
                    return;
                }

                const char* requiredFields[] = {
                    "requestId",
                    "roomId",
                    "startsAt",
                    "endsAt",
                    "label"
                };

                bool validFields = (body.size() == 5);

                for (const char* field : requiredFields)
                {
                    if (!body.contains(field) ||
                        !body.at(field).is_string())
                    {
                        validFields = false;
                        break;
                    }
                }

                if (!validFields)
                {
                    res.status = 400;
                    res.set_content(
                        R"({"error":{"code":"INVALID_REQUEST","message":"Missing, extra, or invalid booking fields."}})",
                        "application/json"
                    );
                    return;
                }

                const auto hasUtcFormat = [](const std::string& value)
                    {
                        if (value.size() != 24)
                            return false;

                        for (std::size_t i = 0; i < value.size(); ++i)
                        {
                            char expected = '\0';

                            switch (i)
                            {
                            case 4:
                            case 7:  expected = '-'; break;
                            case 10: expected = 'T'; break;
                            case 13:
                            case 16: expected = ':'; break;
                            case 19: expected = '.'; break;
                            case 23: expected = 'Z'; break;
                            }

                            if (expected != '\0')
                            {
                                if (value[i] != expected)
                                    return false;
                            }
                            else if (value[i] < '0' || value[i] > '9')
                            {
                                return false;
                            }
                        }

                        return true;
                    };

                if (!hasUtcFormat(body.at("startsAt").get<std::string>()) ||
                    !hasUtcFormat(body.at("endsAt").get<std::string>()))
                {
                    res.status = 400;
                    res.set_content(
                        R"({"error":{"code":"INVALID_REQUEST","message":"Invalid UTC timestamp format."}})",
                        "application/json"
                    );
                    return;
                }

                // Check actual UTC calendar and clock values.
                const auto isValidUtcDate = [](const std::string& value)
                    {
                        // The 24-character format was checked above.
                        const auto numberAt = [&value](int pos, int length)
                            {
                                int result = 0;

                                for (int i = 0; i < length; ++i)
                                {
                                    result = result * 10 + (value[pos + i] - '0');
                                }

                                return result;
                            };

                        const int year = numberAt(0, 4);
                        const int month = numberAt(5, 2);
                        const int day = numberAt(8, 2);
                        const int hour = numberAt(11, 2);
                        const int minute = numberAt(14, 2);
                        const int second = numberAt(17, 2);

                        if (month < 1 || month > 12 ||
                            day < 1 || hour > 23 ||
                            minute > 59 || second > 59)
                        {
                            return false;
                        }

                        const int daysInMonth[] = {
                            31, 28, 31, 30, 31, 30,
                            31, 31, 30, 31, 30, 31
                        };

                        const bool leapYear =
                            year % 4 == 0 &&
                            (year % 100 != 0 || year % 400 == 0);

                        int maxDay = daysInMonth[month - 1];

                        if (month == 2 && leapYear)
                        {
                            maxDay = 29;
                        }

                        return day <= maxDay;
                    };

                if (!isValidUtcDate(body.at("startsAt").get<std::string>()) ||
                    !isValidUtcDate(body.at("endsAt").get<std::string>()))
                {
                    res.status = 400;
                    res.set_content(
                        R"({"error":{"code":"INVALID_REQUEST","message":"Invalid calendar date or clock time."}})",
                        "application/json"
                    );
                    return;
                }

                // Convert a validated UTC timestamp to UtcTime.
                const auto parseUtcTime = [](const std::string& value) -> UtcTime
                    {
                        const auto numberAt = [&value](int pos, int length)
                            {
                                std::int64_t result = 0;

                                for (int i = 0; i < length; ++i)
                                {
                                    result = result * 10 + (value[pos + i] - '0');
                                }

                                return result;
                            };

                        std::int64_t year = numberAt(0, 4);
                        const std::int64_t month = numberAt(5, 2);
                        const std::int64_t day = numberAt(8, 2);

                        const std::int64_t hour = numberAt(11, 2);
                        const std::int64_t minute = numberAt(14, 2);
                        const std::int64_t second = numberAt(17, 2);
                        const std::int64_t millisecond = numberAt(20, 3);

                        // Gregorian date to days since 1970-01-01.
                        year -= (month <= 2);

                        const std::int64_t era =
                            (year >= 0 ? year : year - 399) / 400;

                        const std::int64_t yearOfEra = year - era * 400;
                        const std::int64_t adjustedMonth =
                            month + (month > 2 ? -3 : 9);

                        const std::int64_t dayOfYear =
                            (153 * adjustedMonth + 2) / 5 + day - 1;

                        const std::int64_t daysOfEra =
                            yearOfEra * 365 + yearOfEra / 4 -
                            yearOfEra / 100 + dayOfYear;

                        const std::int64_t days =
                            era * 146097 + daysOfEra - 719468;

                        const std::int64_t totalMilliseconds =
                            days * 86400000LL +
                            hour * 3600000LL +
                            minute * 60000LL +
                            second * 1000LL +
                            millisecond;

                        return UtcTime{
                            std::chrono::milliseconds{ totalMilliseconds }
                        };
                    };

                const UtcTime startsAt =
                    parseUtcTime(body.at("startsAt").get<std::string>());

                const UtcTime endsAt =
                    parseUtcTime(body.at("endsAt").get<std::string>());

                BookingRequest bookingRequest{
                    body.at("requestId").get<std::string>(),
                    body.at("roomId").get<std::string>(),
                    TimeRange{ startsAt, endsAt },
                    body.at("label").get<std::string>()
                };

                Status validationStatus =
                    BookingService::validate(bookingRequest);

                if (std::holds_alternative<Error>(validationStatus))
                {
                    res.status = 400;
                    res.set_content(
                        R"({"error":{"code":"INVALID_REQUEST","message":"Invalid booking data or time interval."}})",
                        "application/json"
                    );
                    return;
                }
                auto result = service_.createBooking(bookingRequest);

                    if (const auto* created =
                        std::get_if<BookingCreateResult>(&result))
                    {
                        const auto serializationFailed = [&res]()
                            {
                                res.status = 500;
                                res.set_content(
                                    R"({"error":{"code":"RESPONSE_SERIALIZATION_FAILED","message":"The booking is stored, but its response could not be prepared."}})",
                                    "application/json"
                                );
                            };

                        try
                        {
                            const Booking& booking = created->booking;

                            const std::string start =
                                toUtcString(booking.interval.start);

                            const std::string end =
                                toUtcString(booking.interval.end);

                            const std::string createdAt =
                                toUtcString(booking.createdAt);

                            if (start.empty() || end.empty() ||
                                createdAt.empty())
                            {
                                serializationFailed();
                                return;
                            }

                            nlohmann::json response = {
                                { "booking",{
                                    { "id", booking.id },
                                    { "roomId", booking.roomId },
                                    { "startsAt", start },
                                    { "endsAt", end },
                                    { "label", booking.syntheticLabel },
                                    { "createdAt", createdAt }
                                } }
                            };

                            res.set_content(
                                response.dump(),
                                "application/json"
                            );

                            res.status = created->created ? 201 : 200;
                        }
                        catch (...)
                        {
                            serializationFailed();
                        }

                        return;
                    }

                const Error& error = std::get<Error>(result);

                int status = 503;
                std::string code = "STORAGE_UNAVAILABLE";

                switch (error.code)
                {
                case ErrorCode::InvalidArgument:
                    status = 400;
                    code = "INVALID_REQUEST";
                    break;
                case ErrorCode::NotFound:
                    status = 404;
                    code = "ROOM_NOT_FOUND";
                    break;
                case ErrorCode::OverlapRejected:
                    status = 409;
                    code = "BOOKING_OVERLAP";
                    break;
                case ErrorCode::Conflict:
                    status = 409;
                    code = "REQUEST_ID_CONFLICT";
                    break;
                case ErrorCode::OutcomeUncertain:
                    status = 503;
                    code = "WRITE_OUTCOME_UNCERTAIN";
                    break;
                default:
                    break;
                }

                nlohmann::json errorResponse = {
                    { "error",{
                        { "code", code },
                        { "message", "Booking request could not be completed." }
                    } }
                };

                res.status = status;
                res.set_content(
                    errorResponse.dump(), "application/json");

            });
        return std::monostate{};
    }
}
