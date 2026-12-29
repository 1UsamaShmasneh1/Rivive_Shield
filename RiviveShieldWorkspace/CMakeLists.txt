# CMakeList.txt : CMake project for RiviveShieldWorkspace, include source and define
# project specific logic here.
#
cmake_minimum_required (VERSION 3.21)

# Enable Hot Reload for MSVC compilers if supported.
if (POLICY CMP0141)
  cmake_policy(SET CMP0141 NEW)
  set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<IF:$<AND:$<C_COMPILER_ID:MSVC>,$<CXX_COMPILER_ID:MSVC>>,$<$<CONFIG:Debug,RelWithDebInfo>:EditAndContinue>,$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>>")
endif()

project ("RiviveShieldWorkspace")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)
option(RIVIVE_BUILD_APP "Build desktop GUI and BookingBackend targets requiring vcpkg dependencies" ON)
option(RIVIVE_RS20 "Build integrated Windows product" ${RIVIVE_BUILD_APP})
if(RIVIVE_RS20)
  if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Windows x64 and MSVC required")
  endif()
endif()

if(RIVIVE_BUILD_APP)
  add_subdirectory("RiviveShield")
  add_subdirectory(third_party/sqlite)
  set(schema "${PROJECT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/booking_proposed.sql")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${schema}")
  file(READ "${schema}" RS24_BOOKING_SCHEMA_SQL)
  configure_file(BookingBackend/SqliteBookingSchema.h.in generated/SqliteBookingSchema.h @ONLY)
  add_subdirectory(BookingBackend)
  if(BUILD_TESTING)
    add_subdirectory(tests)
  endif()
endif()

add_subdirectory("Diagnosis")
add_subdirectory("IncidentCore")

option(RIVIVE_RS25_ACCEPTANCE "Enable separate Windows recovery acceptance fixture" OFF)
if(RIVIVE_RS20 OR RIVIVE_RS25_ACCEPTANCE)
    if(NOT WIN32 OR NOT RIVIVE_BUILD_APP)
        message(FATAL_ERROR "RS25 acceptance requires a Windows desktop build")
    endif()
    include(CTest)
    add_subdirectory(IncidentCodec)
    add_subdirectory(IncidentRuntime)
    if(RIVIVE_RS20)
        add_subdirectory(Monitor)
        include(RS20.cmake)
    endif()
endif()

set(RS13_ITEM6_ROOT "" CACHE PATH "Optional P3-R2 incident sources for local RS-13 integration checks")
if(RS13_ITEM6_ROOT)
    include(Diagnosis/RS13Integration.cmake)
endif()
