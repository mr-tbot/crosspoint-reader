add_executable(FsHelpersTest
  FsHelpersTest.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_include_directories(FsHelpersTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Utf8
)

target_link_libraries(FsHelpersTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(FsHelpersTest)

# The configuration that ships on PSRAM boards, where MOBI and PDF books are converted.
add_executable(FsHelpersPsramTest
  FsHelpersTest.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(FsHelpersPsramTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Utf8
)
target_compile_definitions(FsHelpersPsramTest PRIVATE BOARD_HAS_PSRAM)
target_link_libraries(FsHelpersPsramTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(FsHelpersPsramTest TEST_PREFIX "Psram.")
