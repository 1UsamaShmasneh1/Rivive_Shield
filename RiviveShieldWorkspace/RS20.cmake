find_package(wxWidgets CONFIG REQUIRED)
find_package(httplib CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_program(NODE_EXE node REQUIRED)
set(web "${PROJECT_SOURCE_DIR}/BookingWeb")
set(bundle "${CMAKE_BINARY_DIR}/bin/web")
add_custom_command(OUTPUT "${bundle}/client.js" "${bundle}/index.html" "${bundle}/style.css"
    COMMAND "${NODE_EXE}" build.mjs
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${bundle}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different dist/client.js dist/index.html dist/style.css "${bundle}"
    WORKING_DIRECTORY "${web}"
    DEPENDS ${web}/build.mjs ${web}/booking.mjs ${web}/client.jsx ${web}/time.mjs
            ${web}/request.mjs ${web}/index.html ${web}/style.css ${web}/package-lock.json VERBATIM)
add_custom_target(BookingAssets DEPENDS "${bundle}/client.js" "${bundle}/index.html" "${bundle}/style.css")
add_dependencies(BookingBackend BookingAssets)

add_executable(RiviveShield WIN32 RiviveShield/RiviveShield.cpp RiviveShield/WxDesktopView.cpp
    RiviveShield/DesktopPresenter.cpp RiviveShield/RiviveShield.manifest RiviveShield/RiviveShield.rc
    IncidentCore/ControllerRuntime.cpp)
target_compile_definitions(RiviveShield PRIVATE RIVIVE_RS20)
target_link_libraries(RiviveShield PRIVATE wx::core wx::base httplib::httplib nlohmann_json::nlohmann_json rs11_monitor rs25_runtime)
set_target_properties(BookingBackend RiviveShield PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
string(REGEX REPLACE "(^| )/W[0-4]( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
target_compile_options(RiviveShield PRIVATE /W4 /WX /permissive- /utf-8)
if(BUILD_TESTING)
    # Recorded observations and an in-memory RS-11 stream. No live capture or process control.
    add_executable(rs12_http_checks Diagnosis/DiagnosticAgentTests.cpp)
    target_link_libraries(rs12_http_checks PRIVATE rs11_monitor rs25_runtime)
    target_compile_options(rs12_http_checks PRIVATE /W4 /WX /permissive-)
    foreach(mode IN ITEMS recorded tracker)
        add_test(NAME rs12_http_${mode} COMMAND rs12_http_checks ${mode})
        set_tests_properties(rs12_http_${mode} PROPERTIES TIMEOUT 15)
    endforeach()
    add_test(NAME rs20_react COMMAND "${NODE_EXE}" --test request.test.mjs time.test.mjs)
    set_tests_properties(rs20_react PROPERTIES WORKING_DIRECTORY "${web}")
endif()
if(BUILD_TESTING)
    add_executable(rs20_owner_checks tests/RS20Owner.cpp IncidentCore/ControllerRuntime.cpp)
    target_compile_definitions(rs20_owner_checks PRIVATE RIVIVE_RS20)
    target_link_libraries(rs20_owner_checks PRIVATE rs11_monitor rs25_runtime)
    target_compile_options(rs20_owner_checks PRIVATE /W4 /WX /permissive- /utf-8)
    add_dependencies(rs20_owner_checks BookingAssets)
    foreach(mode IN ITEMS single uncorroborated bundle budget)
        add_test(NAME rs20_${mode} COMMAND rs20_owner_checks ${mode} "${bundle}/client.js")
        set_tests_properties(rs20_${mode} PROPERTIES TIMEOUT 12)
    endforeach()
endif()

if(BUILD_TESTING)
    add_executable(rs14_view_checks tests/RS14View.cpp RiviveShield/WxDesktopView.cpp
        RiviveShield/RiviveShield.manifest RiviveShield/RiviveShield.rc)
    target_compile_options(rs14_view_checks PRIVATE /W4 /WX /permissive- /utf-8)
    target_include_directories(rs14_view_checks PRIVATE
        "${PROJECT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts")
    target_link_libraries(rs14_view_checks PRIVATE wx::core wx::base)
    add_test(NAME rs14_view_updates COMMAND rs14_view_checks)
    set_tests_properties(rs14_view_updates PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
endif()
