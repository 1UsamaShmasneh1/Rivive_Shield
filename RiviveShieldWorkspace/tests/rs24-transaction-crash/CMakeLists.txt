if(NOT TARGET rs24_review_booking OR NOT TARGET rs24_review_store)
    message(FATAL_ERROR "Use the verified RS-24 W11/W12 external kit.")
endif()

add_executable(rs24_transaction_crash_tests TransactionCrashTests.cpp)
target_compile_features(rs24_transaction_crash_tests PRIVATE cxx_std_17)
target_compile_options(rs24_transaction_crash_tests PRIVATE /W4 /WX /permissive-)
target_link_libraries(rs24_transaction_crash_tests PRIVATE rs24_review_booking rs24_review_store)

foreach(store IN ITEMS booking incident)
    add_test(NAME RS24_W11_${store}_before_commit
        COMMAND rs24_transaction_crash_tests --case ${store}_before_commit)
    add_test(NAME RS24_W12_${store}_after_commit
        COMMAND rs24_transaction_crash_tests --case ${store}_after_commit)
    set_tests_properties(RS24_W11_${store}_before_commit RS24_W12_${store}_after_commit
        PROPERTIES TIMEOUT 60)
endforeach()
