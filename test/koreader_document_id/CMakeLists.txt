add_executable(KOReaderDocumentIdTest
  KOReaderDocumentIdTest.cpp
  ${REPO_ROOT}/lib/KOReaderSync/KOReaderDocumentId.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(KOReaderDocumentIdTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/book_conversion/stubs
  ${REPO_ROOT}/test/fs_helpers/stubs
  ${REPO_ROOT}/lib/KOReaderSync
  ${REPO_ROOT}/lib/BookConvert
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Utf8
)
# Converted books exist only where conversion is built (PSRAM boards).
target_compile_definitions(KOReaderDocumentIdTest PRIVATE BOARD_HAS_PSRAM)
target_link_libraries(KOReaderDocumentIdTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(KOReaderDocumentIdTest)
