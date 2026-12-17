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


option(RIVIVE_TEST_OPERATOR_UI "Run RS-14 window checks on an interactive Windows desktop" OFF)
if(RIVIVE_TEST_OPERATOR_UI)
  if(NOT MSVC OR NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "RS-14 window checks require Visual Studio on Windows x64.")
  endif()
  enable_testing()
endif()

add_subdirectory("RiviveShield")

add_subdirectory("BookingBackend")
