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

option(RIVIVE_BUILD_APP "Build the desktop and booking applications" ON)
if(RIVIVE_BUILD_APP)
    add_subdirectory("RiviveShield")
    add_subdirectory("BookingBackend")
endif()

enable_testing()
add_library(rs13_plan_policy STATIC Diagnosis/PlanPolicy.cpp)
target_include_directories(rs13_plan_policy PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts")
add_executable(rs13_plan_policy_checks Diagnosis/PlanPolicyTests.cpp)
target_link_libraries(rs13_plan_policy_checks PRIVATE rs13_plan_policy)
if(MSVC)
    # Older CMake policies supply /W3. Keep the application subdirectories unchanged.
    string(REGEX REPLACE "(^| )/W[0-4]( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    foreach(target rs13_plan_policy rs13_plan_policy_checks)
        target_compile_options(${target} PRIVATE /W4 /WX /permissive-)
    endforeach()
endif()
add_test(NAME RS13_plan_policy COMMAND rs13_plan_policy_checks)
