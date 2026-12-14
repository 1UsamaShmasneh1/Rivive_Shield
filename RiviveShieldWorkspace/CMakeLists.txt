# CMakeList.txt : CMake project for RiviveShieldWorkspace, include source and define
# project specific logic here.
#
cmake_minimum_required (VERSION 3.10)

# Enable Hot Reload for MSVC compilers if supported.
if (POLICY CMP0141)
  cmake_policy(SET CMP0141 NEW)
  set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<IF:$<AND:$<C_COMPILER_ID:MSVC>,$<CXX_COMPILER_ID:MSVC>>,$<$<CONFIG:Debug,RelWithDebInfo>:EditAndContinue>,$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>>")
endif()

project ("RiviveShieldWorkspace")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

option(RIVIVE_BUILD_APP "Build desktop GUI and BookingBackend targets requiring vcpkg dependencies" ON)
if(RIVIVE_BUILD_APP)
  add_subdirectory("RiviveShield")
  add_subdirectory("BookingBackend")
endif()

add_subdirectory("Diagnosis")

option(RIVIVE_BUILD_RS15_TESTS "Build the isolated Windows x64 ownership and dispatch checks" OFF)
if(RIVIVE_BUILD_RS15_TESTS)
  add_subdirectory("RS15Tests")
endif()
