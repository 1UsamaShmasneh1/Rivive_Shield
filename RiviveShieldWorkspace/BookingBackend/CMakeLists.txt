add_executable(BookingBackend
    "BookingBackend.cpp"
    "BookingBackend.h"
    "SqliteBookingRepository.cpp"
)

target_include_directories(BookingBackend PRIVATE
    "${PROJECT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts"
    "${CMAKE_BINARY_DIR}/generated"
)
target_link_libraries(BookingBackend PRIVATE rivive_sqlite)

find_package(httplib CONFIG REQUIRED)
target_link_libraries(BookingBackend PRIVATE httplib::httplib)

find_package(nlohmann_json CONFIG REQUIRED)
target_link_libraries(BookingBackend PRIVATE nlohmann_json::nlohmann_json)

if(BUILD_TESTING)
    add_executable(BookingHttpTests
        BookingHttpTests.cpp
        BookingBackend.cpp
        BookingBackend.h
    )
    target_compile_definitions(BookingHttpTests PRIVATE RS08_HTTP_TESTS)
    target_link_libraries(BookingHttpTests PRIVATE
        rivive_sqlite
        httplib::httplib
        nlohmann_json::nlohmann_json
    )
    add_test(NAME RS08_booking_http COMMAND BookingHttpTests)
endif()

if(BUILD_TESTING)
    add_executable(BookingSqliteIntegrationTests
        BookingSqliteIntegrationTests.cpp
        BookingBackend.cpp
        SqliteBookingRepository.cpp
    )
    target_compile_definitions(BookingSqliteIntegrationTests PRIVATE RS08_HTTP_TESTS)
    target_include_directories(BookingSqliteIntegrationTests PRIVATE
        "${PROJECT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts"
        "${CMAKE_BINARY_DIR}/generated"
    )
    target_link_libraries(BookingSqliteIntegrationTests PRIVATE
        rivive_sqlite httplib::httplib nlohmann_json::nlohmann_json
    )
    add_test(NAME RS08_booking_sqlite_restart COMMAND BookingSqliteIntegrationTests)
    set_tests_properties(RS08_booking_sqlite_restart PROPERTIES TIMEOUT 30)
endif()
