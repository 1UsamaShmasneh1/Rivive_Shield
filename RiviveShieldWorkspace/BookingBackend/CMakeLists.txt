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