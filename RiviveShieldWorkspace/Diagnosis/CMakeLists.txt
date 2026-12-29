cmake_minimum_required(VERSION 3.10)
project(RiviveShieldRS25Checks LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
enable_testing()

add_library(rs25_rules STATIC
    CompiledRuleCatalogue.cpp
    DiagnosisProposal.cpp
  PostClaimRevalidation.cpp
)

# One implementation shared by diagnosis, policy checks and recovery.
add_library(rs13_plan_policy STATIC PlanPolicy.cpp)
target_include_directories(rs13_plan_policy PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts")
target_link_libraries(rs25_rules PUBLIC rs13_plan_policy)
add_executable(rs13_plan_policy_checks PlanPolicyTests.cpp)
target_link_libraries(rs13_plan_policy_checks PRIVATE rs13_plan_policy)
add_test(NAME RS13_plan_policy COMMAND rs13_plan_policy_checks)
add_executable(rs13_boundary_checks PlanPolicyBoundaryTests.cpp)
target_link_libraries(rs13_boundary_checks PRIVATE rs25_rules)
add_test(NAME RS13_boundaries COMMAND rs13_boundary_checks)

add_library(rs25_win_ownership STATIC
    WindowsOwnedDemoProcess.cpp
    WindowsConnectionObserver.cpp
    OwnedDiagnosisBridge.cpp
)
target_link_libraries(rs25_win_ownership PUBLIC rs25_rules)
if(WIN32)
    target_link_libraries(rs25_win_ownership PUBLIC iphlpapi ws2_32)
endif()

add_executable(rs25_catalogue_checks CompiledRuleCatalogueTests.cpp)
add_executable(rs25_proposal_checks DiagnosisProposalTests.cpp)
add_executable(rs25_win_proof_checks WindowsOwnedProofTests.cpp)
add_executable(rs25_workspace_integration_checks WorkspaceIntegrationTests.cpp)
add_executable(rs25_post_claim_revalidation_checks PostClaimRevalidationTests.cpp)

if(WIN32 AND RIVIVE_BUILD_APP)
    find_package(unofficial-sqlite3 CONFIG REQUIRED)
    add_executable(rs25_post_stop_sqlite_checks PostStopSqliteTests.cpp)
    target_link_libraries(rs25_post_stop_sqlite_checks PRIVATE rs25_win_ownership unofficial::sqlite3::sqlite3)
    if(MSVC)
        target_compile_options(rs25_post_stop_sqlite_checks PRIVATE /W4 /WX /permissive-)
    endif()
    add_test(NAME rs25_post_stop_sqlite_checks COMMAND rs25_post_stop_sqlite_checks)
    set_tests_properties(rs25_post_stop_sqlite_checks PROPERTIES TIMEOUT 30)
endif()

foreach(check rs25_catalogue_checks rs25_proposal_checks rs25_post_claim_revalidation_checks)
    target_link_libraries(${check} PRIVATE rs25_rules)
    add_test(NAME ${check} COMMAND ${check})
endforeach()

foreach(check rs25_win_proof_checks rs25_workspace_integration_checks)
    target_link_libraries(${check} PRIVATE rs25_win_ownership)
    add_test(NAME ${check} COMMAND ${check})
endforeach()

if(MSVC)
    string(REGEX REPLACE "(^| )/W[0-4]( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
add_executable(rs25_recovery_p03_workflow_checks RecoveryP03WorkflowTests.cpp)
target_link_libraries(rs25_recovery_p03_workflow_checks PRIVATE rs25_rules)
add_test(NAME rs25_recovery_p03_workflow_checks COMMAND rs25_recovery_p03_workflow_checks)

    foreach(target rs13_boundary_checks rs13_plan_policy rs13_plan_policy_checks rs25_rules rs25_win_ownership rs25_catalogue_checks rs25_proposal_checks rs25_post_claim_revalidation_checks rs25_win_proof_checks rs25_workspace_integration_checks rs25_recovery_p03_workflow_checks)
        target_compile_options(${target} PRIVATE /W4 /WX /permissive-)
    endforeach()
endif()
