add_executable(rs24_booking_tests
	"BookingRepositoryTests.cpp"
	"../BookingBackend/SqliteBookingRepository.cpp"
)
target_include_directories(rs24_booking_tests PRIVATE
	"${PROJECT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts"
	"${PROJECT_SOURCE_DIR}"
	"${PROJECT_BINARY_DIR}/generated"
)
target_compile_definitions(rs24_booking_tests PRIVATE RS24_SQLITE_TESTING)
target_link_libraries(rs24_booking_tests PRIVATE rivive_sqlite)

set(RS24_BOOKING_TEST_CASES
	booking_creation_reopen
	booking_initialize_new_existing_files
	booking_initialize_new_failure
	booking_initialize_new_concurrent
	booking_open_modes_and_corruption
	booking_schema_compatibility
	booking_idempotency_and_conflict
	booking_overlap_adjacency_and_rooms
	booking_input_limits
	booking_busy_timeout
	booking_explicit_rollback
	booking_uncertain_receipt
	sqlite_source_identity
)
if(WIN32)
	list(APPEND RS24_BOOKING_TEST_CASES
		booking_two_processes
		booking_crash_before_commit
		booking_crash_after_commit
	)
endif()

foreach(test_case IN LISTS RS24_BOOKING_TEST_CASES)
	add_test(NAME "RS24_${test_case}" COMMAND rs24_booking_tests --case "${test_case}")
	set_tests_properties("RS24_${test_case}" PROPERTIES TIMEOUT 30)
endforeach()

# RS-09 Item 1 - Healthy Booking Fixture
if(WIN32)
    add_executable(rs09_healthy_fixture
        "RS09HealthyFixture.cpp"
        "../BookingBackend/SqliteBookingRepository.cpp"
    )

    target_include_directories(rs09_healthy_fixture PRIVATE
        "${PROJECT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts"
        "${PROJECT_SOURCE_DIR}"
        "${PROJECT_BINARY_DIR}/generated"
    )

      find_package(nlohmann_json CONFIG REQUIRED)

    target_link_libraries(rs09_healthy_fixture PRIVATE
        rivive_sqlite
        ws2_32
        iphlpapi
        nlohmann_json::nlohmann_json
    )

    target_compile_features(rs09_healthy_fixture PRIVATE cxx_std_17)

    add_dependencies(rs09_healthy_fixture BookingBackend)

    add_test(
        NAME RS09_healthy
        COMMAND rs09_healthy_fixture $<TARGET_FILE:BookingBackend>
    )

    set_tests_properties(RS09_healthy PROPERTIES TIMEOUT 60)

    # RS-09 Item 2 - Owned Fixture Process Exit
    add_test(
        NAME RS09_owned_process_exit
        COMMAND rs09_healthy_fixture
            $<TARGET_FILE:BookingBackend>
            --owned-process-exit
    )

    set_tests_properties(RS09_owned_process_exit PROPERTIES TIMEOUT 60)
    # RS-09 Item 3 - Complete HTTP 500 Response
    add_test(
        NAME RS09_complete_http_500
        COMMAND rs09_healthy_fixture
            $<TARGET_FILE:BookingBackend>
            --complete-http-500
    )

    set_tests_properties(RS09_complete_http_500 PROPERTIES TIMEOUT 60)

    # RS-09 Item 4 - Delayed / Segmented Complete Response
    add_test(
        NAME RS09_segmented_complete
        COMMAND rs09_healthy_fixture
            $<TARGET_FILE:BookingBackend>
            --segmented-complete
    )

    set_tests_properties(RS09_segmented_complete PROPERTIES TIMEOUT 60)

    # RS-09 Item 5 - Incomplete HTTP Response
    add_test(
        NAME RS09_incomplete_response
        COMMAND rs09_healthy_fixture
            $<TARGET_FILE:BookingBackend>
            --incomplete-response
    )

    set_tests_properties(RS09_incomplete_response PROPERTIES TIMEOUT 60)

    # RS-09 Item 6 - Silent / No Response
    add_test(
        NAME RS09_silent_no_response
        COMMAND rs09_healthy_fixture
            $<TARGET_FILE:BookingBackend>
            --silent-no-response
    )

    set_tests_properties(RS09_silent_no_response PROPERTIES TIMEOUT 60)

    # RS-09 Item 7 - Serial HTTP/1.1 Session
    add_test(
        NAME RS09_serial_post_get
        COMMAND rs09_healthy_fixture
            $<TARGET_FILE:BookingBackend>
            --serial-post-get
    )

    set_tests_properties(RS09_serial_post_get PROPERTIES TIMEOUT 60)
endif()