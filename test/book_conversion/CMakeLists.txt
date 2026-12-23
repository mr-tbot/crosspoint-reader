# lib/BookConvert (MOBI/PDF -> EPUB converters, ZipWriter, PngWriter) built with
# AddressSanitizer + UBSan and driven by test_book_conversion.py on generated samples.
set(BOOK_CONVERSION_SOURCES
  ${REPO_ROOT}/lib/BookConvert/BookConvert.cpp
  ${REPO_ROOT}/lib/BookConvert/PngWriter.cpp
  ${REPO_ROOT}/lib/BookConvert/ZipWriter.cpp
  ${REPO_ROOT}/lib/BookConvert/mobi/MobiParser.cpp
  ${REPO_ROOT}/lib/BookConvert/mobi/MobiToEpub.cpp
  ${REPO_ROOT}/lib/BookConvert/pdf/PdfDoc.cpp
  ${REPO_ROOT}/lib/BookConvert/pdf/PdfFont.cpp
  ${REPO_ROOT}/lib/BookConvert/pdf/PdfImage.cpp
  ${REPO_ROOT}/lib/BookConvert/pdf/PdfLexer.cpp
  ${REPO_ROOT}/lib/BookConvert/pdf/PdfText.cpp
  ${REPO_ROOT}/lib/BookConvert/pdf/PdfToEpub.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  ${REPO_ROOT}/lib/ZipFile/ZipFile.cpp
  ${REPO_ROOT}/lib/miniz/src/InflateStream.cpp
  ${REPO_ROOT}/lib/miniz/src/miniz_impl.c
  ${REPO_ROOT}/lib/Memory/BuildScratch.cpp
  ${REPO_ROOT}/lib/hal/HalMemory.cpp
)

add_executable(BookConversionHarness BookConversionHarness.cpp ${BOOK_CONVERSION_SOURCES})
target_include_directories(BookConversionHarness PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/fs_helpers/stubs
  ${REPO_ROOT}/test/zip_file/stubs
  ${REPO_ROOT}/lib/BookConvert
  ${REPO_ROOT}/lib/JpegFrame
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/ZipFile
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/hal
  ${REPO_ROOT}/lib/miniz/src
)
set(BOOK_CONVERSION_SANITIZE -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
target_compile_options(BookConversionHarness PRIVATE ${BOOK_CONVERSION_SANITIZE} -O1 -g)
target_link_options(BookConversionHarness PRIVATE ${BOOK_CONVERSION_SANITIZE})
target_link_libraries(BookConversionHarness PRIVATE crosspoint_test_common)
# ZipFile's EOCD scan reads an unaligned uint32_t (fine on the targets, UB for UBSan);
# it is the reference reader here, not code under test.
set_source_files_properties(${REPO_ROOT}/lib/ZipFile/ZipFile.cpp PROPERTIES COMPILE_OPTIONS -fno-sanitize=alignment)

add_test(NAME BookConversion
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_book_conversion.py $<TARGET_FILE:BookConversionHarness>)
