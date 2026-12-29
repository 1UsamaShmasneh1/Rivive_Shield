add_executable(RS25Fixture WIN32 "Acceptance.cpp" "RiviveShield.h")

if(MSVC)
    string(REGEX REPLACE "(^| )/W[0-4]( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    target_compile_options(RS25Fixture PRIVATE /W4 /WX /permissive- /utf-8)
endif()
find_package(wxWidgets CONFIG REQUIRED)
target_link_libraries(RS25Fixture PRIVATE wx::core wx::base)

find_package(llhttp CONFIG REQUIRED)
target_link_libraries(RS25Fixture PRIVATE llhttp::llhttp_static)

find_package(PcapPlusPlus CONFIG REQUIRED)
target_link_libraries(RS25Fixture PRIVATE PcapPlusPlus::Pcap++)
