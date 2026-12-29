add_library(rs18_incident_core STATIC IncidentOrchestrator.cpp ControllerRuntime.cpp ../IncidentRuntime/IncidentStateMachine.cpp)
target_include_directories(rs18_incident_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts")

add_executable(rs18_single_active_incident_tests
    IncidentOrchestratorTests.cpp
    IncidentOrchestratorTestDependencies.cpp)
target_link_libraries(rs18_single_active_incident_tests PRIVATE rs18_incident_core rs25_rules)
if(WIN32)
    target_link_libraries(rs18_single_active_incident_tests PRIVATE rs25_win_ownership)
    foreach(mode IN ITEMS setup blocked cancel cancel_save load_failure)
        add_test(NAME rs18_runtime_${mode} COMMAND rs18_single_active_incident_tests runtime_${mode})
        set_tests_properties(rs18_runtime_${mode} PROPERTIES TIMEOUT 20)
    endforeach()
    foreach(mode IN ITEMS history_failure setup_read settings_read settings_write)
        add_test(NAME rs19_${mode} COMMAND rs18_single_active_incident_tests runtime_${mode})
        set_tests_properties(rs19_${mode} PROPERTIES TIMEOUT 20)
    endforeach()
endif()

if(MSVC)
    string(REGEX REPLACE "(^| )/W[0-4]( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    foreach(target rs18_incident_core rs18_single_active_incident_tests)
        target_compile_options(${target} PRIVATE /W4 /WX /permissive-)
    endforeach()
endif()

foreach(scenario IN ITEMS aggregate in_flight uncertain contention storage ownership duplicate setup
                          policy preparation dispatch retirement history)
    add_test(NAME rs18_single_active_${scenario}
        COMMAND rs18_single_active_incident_tests ${scenario})
endforeach()
