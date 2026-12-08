#include <httplib.h>
#include <sqlite3.h>

#include <iostream>

namespace {
constexpr int kExpectedSqliteVersion = 3054001;
constexpr char kExpectedSqliteSourceId[] =
    "2026-10-16 14:45:20 555e07ef33f69a0957d24d8e555b702464a131d6f1607f4c3c1e4551e8e6ca76";
}

int main()
{
    std::cout << "SQLite version: " << sqlite3_libversion() << '\n'
              << "SQLite source ID: " << sqlite3_sourceid() << '\n';

    if (sqlite3_libversion_number() != kExpectedSqliteVersion ||
        sqlite3_stricmp(sqlite3_sourceid(), kExpectedSqliteSourceId) != 0) {
        std::cerr << "SQLite runtime source identity mismatch.\n";
        return 1;
    }

    httplib::Server server;
    std::cout << "cpp-httplib server object created successfully.\n";
    return 0;
}