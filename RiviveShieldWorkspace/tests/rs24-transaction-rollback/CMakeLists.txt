if(NOT TARGET rs24_review_store OR NOT TARGET rs24_review_booking)
    message(FATAL_ERROR "Configure W10 via the verified external W10 kit.")
endif()

add_executable(rs24_w10_transaction_rollback_tests TransactionRollbackTests.cpp)
target_compile_features(rs24_w10_transaction_rollback_tests PRIVATE cxx_std_17)
target_compile_options(rs24_w10_transaction_rollback_tests PRIVATE /W4 /WX /permissive-)
target_link_libraries(rs24_w10_transaction_rollback_tests PRIVATE
    rs24_review_store rs24_review_booking)

foreach(case_name IN ITEMS booking_constraint incident_constraint)
    add_test(NAME "RS24_W10_${case_name}"
        COMMAND rs24_w10_transaction_rollback_tests --case "${case_name}")
    set_tests_properties("RS24_W10_${case_name}" PROPERTIES TIMEOUT 60)
endforeach()
