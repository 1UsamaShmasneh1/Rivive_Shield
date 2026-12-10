# CMakeList.txt : CMake project for RiviveShieldWorkspace, include source and define
# project specific logic here.
#
cmake_minimum_required (VERSION 3.10)

# Enable Hot Reload for MSVC compilers if supported.
if (POLICY CMP0141)
  cmake_policy(SET CMP0141 NEW)
  set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<IF:$<AND:$<C_COMPILER_ID:MSVC>,$<CXX_COMPILER_ID:MSVC>>,$<$<CONFIG:Debug,RelWithDebInfo>:EditAndContinue>,$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>>")
endif()

project ("RiviveShieldWorkspace" LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)


add_subdirectory("third_party/sqlite")

set(RS24_BOOKING_SCHEMA_FILE "${CMAKE_CURRENT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/booking_proposed.sql")
file(READ "${RS24_BOOKING_SCHEMA_FILE}" RS24_BOOKING_SCHEMA_SQL)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/BookingBackend/SqliteBookingSchema.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/SqliteBookingSchema.h"
    @ONLY
)

add_subdirectory("RiviveShield")
add_subdirectory("BookingBackend")

include(CTest)
add_subdirectory("IncidentCodec")
add_subdirectory("IncidentSqlite")
if(BUILD_TESTING)
    add_subdirectory("tests")
endif()
