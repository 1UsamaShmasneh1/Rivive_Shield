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
