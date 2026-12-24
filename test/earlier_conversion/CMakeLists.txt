# Where the earlier Murphy M3 firmware kept its converted MOBI/PDF books, and when the
# reader opens one of them instead of converting again (lib/BookConvert/EarlierConversion.h).
add_executable(EarlierConversionTest EarlierConversionTest.cpp)
target_include_directories(EarlierConversionTest PRIVATE ${REPO_ROOT}/lib/BookConvert)
target_link_libraries(EarlierConversionTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(EarlierConversionTest)
