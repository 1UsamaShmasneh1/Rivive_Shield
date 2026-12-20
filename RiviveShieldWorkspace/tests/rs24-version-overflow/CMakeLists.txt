if(NOT TARGET rs24_review_store)
	message(FATAL_ERROR "Expected the isolated RS-18 review store target")
endif()

add_executable(rs24_w15_version_overflow_tests IncidentVersionOverflowTests.cpp)
target_compile_features(rs24_w15_version_overflow_tests PRIVATE cxx_std_17)
target_link_libraries(rs24_w15_version_overflow_tests PRIVATE rs24_review_store)
target_compile_options(rs24_w15_version_overflow_tests PRIVATE /W4 /WX /permissive-)

add_test(NAME RS24_W15_max_valid
	COMMAND rs24_w15_version_overflow_tests --case max_valid)
add_test(NAME RS24_W15_reject_increment
	COMMAND rs24_w15_version_overflow_tests --case reject_increment)
add_test(NAME RS24_W15_reject_wrapped_zero
	COMMAND rs24_w15_version_overflow_tests --case reject_wrapped_zero)
set_tests_properties(
	RS24_W15_max_valid
	RS24_W15_reject_increment
	RS24_W15_reject_wrapped_zero
	PROPERTIES TIMEOUT 60)
