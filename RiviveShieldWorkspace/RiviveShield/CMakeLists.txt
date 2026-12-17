find_package(wxWidgets CONFIG REQUIRED)

set(p3_contracts "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts")

# Compile the adapter against P3-R2 without linking a fake or live core.
add_library(RiviveDesktopPresenter STATIC DesktopPresenter.cpp)
target_include_directories(RiviveDesktopPresenter PRIVATE "${p3_contracts}")

add_executable(RiviveShield WIN32 RiviveShield.cpp WxDesktopView.cpp)
target_include_directories(RiviveShield PRIVATE "${p3_contracts}")
target_link_libraries(RiviveShield PRIVATE wx::core wx::base)
add_dependencies(RiviveShield RiviveDesktopPresenter)

if(MSVC)
    target_sources(RiviveShield PRIVATE RiviveShield.manifest RiviveShield.rc)
    # Older CMake policy defaults append /W3 to the directory's flags.
    string(REGEX REPLACE "(^| )/W3( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    target_compile_options(RiviveShield PRIVATE /W4 /WX /permissive- /utf-8)
    target_compile_options(RiviveDesktopPresenter PRIVATE /W4 /WX /permissive- /utf-8)
endif()

# The original parser/address smoke stays available as an opt-in executable.
find_package(llhttp CONFIG REQUIRED)
find_package(PcapPlusPlus CONFIG REQUIRED)
add_executable(RiviveLibrarySmoke WIN32 EXCLUDE_FROM_ALL LibrarySmoke.cpp)
target_link_libraries(RiviveLibrarySmoke PRIVATE wx::core wx::base llhttp::llhttp_static PcapPlusPlus::Pcap++)

if(RIVIVE_TEST_OPERATOR_UI)
    add_executable(RiviveOperatorWindowTests tests/OperatorWindowTests.cpp)
    target_compile_options(RiviveOperatorWindowTests PRIVATE /W4 /WX /permissive-)
    add_dependencies(RiviveOperatorWindowTests RiviveShield)
    add_test(NAME RS14_operator_window COMMAND RiviveOperatorWindowTests $<TARGET_FILE:RiviveShield>)

    add_executable(RiviveOperatorViewTests tests/OperatorViewTests.cpp WxDesktopView.cpp RiviveShield.manifest RiviveShield.rc)
    target_compile_options(RiviveOperatorViewTests PRIVATE /W4 /WX /permissive- /utf-8)
    target_include_directories(RiviveOperatorViewTests PRIVATE "${p3_contracts}")
    target_link_libraries(RiviveOperatorViewTests PRIVATE wx::core wx::base)
    add_test(NAME RS14_view_lifetime COMMAND RiviveOperatorViewTests)
    set_tests_properties(RS14_operator_window RS14_view_lifetime PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE)
endif()
