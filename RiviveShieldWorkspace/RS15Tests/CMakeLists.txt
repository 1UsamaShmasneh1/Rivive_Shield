if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
   NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    message(FATAL_ERROR "RS-15 checks require Visual Studio targeting Windows x64")
endif()

# These executables deliberately do not share a composition root.
add_executable(rs15_dispatch_checks DispatchTests.cpp RepairExecutor.cpp)
target_link_libraries(rs15_dispatch_checks PRIVATE rs25_rules)

add_executable(rs15_child OwnedChild.cpp)
add_executable(rs15_owned_checks OwnedProcessTests.cpp)
add_dependencies(rs15_owned_checks rs15_child)
target_link_libraries(rs15_owned_checks PRIVATE rs25_win_ownership)

string(REGEX REPLACE "(^| )/W[0-4]( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
foreach(target rs15_dispatch_checks rs15_child rs15_owned_checks)
    target_compile_options(${target} PRIVATE /W4 /WX /permissive- /utf-8)
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts"
        "${CMAKE_CURRENT_SOURCE_DIR}/../Diagnosis")
endforeach()

add_test(NAME rs15_dispatch_isolated COMMAND rs15_dispatch_checks)
add_test(NAME rs15_owned_windows COMMAND rs15_owned_checks)
set_tests_properties(rs15_dispatch_isolated rs15_owned_windows PROPERTIES
    LABELS "RS15" TIMEOUT 25)
