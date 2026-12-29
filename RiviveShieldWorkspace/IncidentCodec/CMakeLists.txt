add_library(rs24_incident_json_codec STATIC
	"IncidentJsonCodec.cpp"
)

target_include_directories(rs24_incident_json_codec PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${PROJECT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts"
)

if(BUILD_TESTING)
	add_executable(rs24_incident_codec_tests
		"../tests/IncidentJsonCodecTests.cpp"
	)

	target_include_directories(rs24_incident_codec_tests PRIVATE
		"${CMAKE_CURRENT_SOURCE_DIR}"
		"${PROJECT_SOURCE_DIR}/../docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts"
	)

	target_link_libraries(rs24_incident_codec_tests PRIVATE rs24_incident_json_codec)

	set(RS24_INCIDENT_CODEC_TEST_CASES
		fixture
		roundtrip
		malformed
		utf8
		enum_variant
		integer_boundaries
		size_limit
		parser_depth
		escaping_empty
	)

	foreach(test_case IN LISTS RS24_INCIDENT_CODEC_TEST_CASES)
		add_test(NAME "RS24_incident_codec_${test_case}" COMMAND rs24_incident_codec_tests --case "${test_case}")
		set_tests_properties("RS24_incident_codec_${test_case}" PROPERTIES TIMEOUT 30)
	endforeach()
endif()
