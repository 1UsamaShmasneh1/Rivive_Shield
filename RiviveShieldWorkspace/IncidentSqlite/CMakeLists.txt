set(RS24_INCIDENT_TEST_SCHEMA_FILE "${PROJECT_SOURCE_DIR}/docs/RS24_INCIDENT_SCHEMA_V1_REVIEW.sql")
file(READ "${RS24_INCIDENT_TEST_SCHEMA_FILE}" RS24_INCIDENT_TEST_SCHEMA_SQL)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file(
	"${CMAKE_CURRENT_SOURCE_DIR}/IncidentSqliteTestSchema.h.in"
	"${CMAKE_CURRENT_BINARY_DIR}/generated/IncidentSqliteTestSchema.h"
	@ONLY
)

add_library(rs24_incident_sqlite_open_validation STATIC
	"IncidentSqliteOpenValidation.cpp"
)
target_include_directories(rs24_incident_sqlite_open_validation
	PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
	PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_link_libraries(rs24_incident_sqlite_open_validation PUBLIC rivive_sqlite)

if(BUILD_TESTING)
	add_executable(rs24_incident_sqlite_open_validation_tests
		"../tests/IncidentSqliteOpenValidationTests.cpp"
	)
	target_include_directories(rs24_incident_sqlite_open_validation_tests PRIVATE
		"${CMAKE_CURRENT_SOURCE_DIR}"
		"${CMAKE_CURRENT_BINARY_DIR}/generated"
	)
	target_link_libraries(rs24_incident_sqlite_open_validation_tests PRIVATE rs24_incident_sqlite_open_validation)

	set(RS24_INCIDENT_SQLITE_OPEN_TEST_CASES
		initialize_open_reopen
		missing_no_create
		nonsqlite_unchanged
		unsupported_version_unchanged
		unexpected_schema_unchanged
		corrupt_sqlite_unchanged
		forced_failure_rollback
		validation_failure_precommit_rollback
		journal_mode_persists_after_rollback
	)
	if(WIN32)
		list(APPEND RS24_INCIDENT_SQLITE_OPEN_TEST_CASES
			crash_before_commit_recovery
			commit_survives_reopen
			concurrent_initialize_new
		)
	endif()
	foreach(test_case IN LISTS RS24_INCIDENT_SQLITE_OPEN_TEST_CASES)
		add_test(NAME "RS24_incident_sqlite_open_${test_case}"
			COMMAND rs24_incident_sqlite_open_validation_tests --case "${test_case}")
		set_tests_properties("RS24_incident_sqlite_open_${test_case}" PROPERTIES TIMEOUT 30)
	endforeach()

	add_executable(rs24_incident_sqlite_history_roundtrip_tests
		"../tests/IncidentSqliteHistoryRoundTripTests.cpp"
	)
	target_include_directories(rs24_incident_sqlite_history_roundtrip_tests PRIVATE
		"${CMAKE_CURRENT_SOURCE_DIR}"
		"${CMAKE_CURRENT_BINARY_DIR}/generated"
		"${PROJECT_SOURCE_DIR}/IncidentCodec"
		"${PROJECT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts"
	)
	target_link_libraries(rs24_incident_sqlite_history_roundtrip_tests PRIVATE
		rs24_incident_json_codec
		rs24_incident_sqlite_open_validation
	)

	foreach(test_case IN ITEMS history_roundtrip history_corrupt_snapshot)
		add_test(NAME "RS24_incident_${test_case}"
			COMMAND rs24_incident_sqlite_history_roundtrip_tests --case "${test_case}")
		set_tests_properties("RS24_incident_${test_case}" PROPERTIES TIMEOUT 30)
	endforeach()
endif()
