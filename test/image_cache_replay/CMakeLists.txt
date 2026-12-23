# Match the firmware decoder pins. JPEGDEC gets the firmware's patches; PNGdec is unmodified.
FetchContent_Declare(pngdec
  GIT_REPOSITORY https://github.com/bitbank2/PNGdec.git
  GIT_TAG 9a9c585fd39d148c5517597b02ce490e0fdb1bb4
  SOURCE_SUBDIR src)
FetchContent_Declare(jpegdec
  GIT_REPOSITORY https://github.com/bitbank2/JPEGDEC.git
  GIT_TAG 86282979224c8a32fd51e091ed5a35b0c699a52b
  SOURCE_SUBDIR src)
if(CMAKE_VERSION VERSION_LESS 3.18)
  FetchContent_Populate(pngdec)
  FetchContent_Populate(jpegdec)
else()
  FetchContent_MakeAvailable(pngdec jpegdec)
endif()

set(png_src "${pngdec_SOURCE_DIR}/src")

# Apply scripts/jpegdec_patches/ in lexical order to a copy, as scripts/patch_jpegdec.py
# does for firmware builds. The copy is its own git repository so `git apply` cannot
# resolve the patch paths against an enclosing checkout.
find_package(Git REQUIRED)
file(GLOB jpegdec_patches "${REPO_ROOT}/scripts/jpegdec_patches/*.patch")
list(SORT jpegdec_patches)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${jpegdec_patches})
set(jpeg_root "${CMAKE_CURRENT_BINARY_DIR}/jpegdec")
file(REMOVE_RECURSE "${jpeg_root}")
file(COPY "${jpegdec_SOURCE_DIR}/src" DESTINATION "${jpeg_root}")
execute_process(COMMAND "${GIT_EXECUTABLE}" init -q WORKING_DIRECTORY "${jpeg_root}")
foreach(patch IN LISTS jpegdec_patches)
  execute_process(COMMAND "${GIT_EXECUTABLE}" apply "${patch}" WORKING_DIRECTORY "${jpeg_root}"
    RESULT_VARIABLE patch_result ERROR_VARIABLE patch_error)
  if(NOT patch_result EQUAL 0)
    message(FATAL_ERROR "JPEGDEC patch ${patch} does not apply: ${patch_error}")
  endif()
endforeach()
set(jpeg_src "${jpeg_root}/src")
add_library(image_decoders_host STATIC
  ${png_src}/PNGdec.cpp
  ${png_src}/adler32.c
  ${png_src}/crc32.c
  ${png_src}/inffast.c
  ${png_src}/inflate.c
  ${png_src}/inftrees.c
  ${png_src}/zutil.c
  ${jpeg_src}/JPEGDEC.cpp)
target_include_directories(image_decoders_host SYSTEM PUBLIC ${png_src} ${jpeg_src})
target_include_directories(image_decoders_host PRIVATE stubs)
target_compile_definitions(image_decoders_host PUBLIC __LINUX__ PNG_MAX_BUFFERED_PIXELS=16416)

set(converters "${REPO_ROOT}/lib/Epub/Epub/converters")
set(image_test_includes
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/GfxRenderer
  ${REPO_ROOT}/lib/GifSupport
  ${REPO_ROOT}/lib/ImageOps/include
  ${REPO_ROOT}/lib/JpegFrame
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/test/bmp_stream_writer/stubs)

# Link the disabled converters alongside the enabled ones without changing firmware APIs.
add_library(image_scalar_converters STATIC ScalarImageDecoders.cpp
  ${converters}/PngToFramebufferConverter.cpp
  ${converters}/JpegToFramebufferConverter.cpp)
target_include_directories(image_scalar_converters PRIVATE ${image_test_includes})
target_compile_definitions(image_scalar_converters PRIVATE CROSSPOINT_ACCELERATED_IMAGES=0
  PngToFramebufferConverter=ScalarPngToFramebufferConverter
  JpegToFramebufferConverter=ScalarJpegToFramebufferConverter)
target_link_libraries(image_scalar_converters PRIVATE crosspoint_test_common PUBLIC image_decoders_host)

add_executable(ImageCacheReplayTest ImageCacheReplayTest.cpp ImageScalingTest.cpp ImagePackedWriterTest.cpp
  ${REPO_ROOT}/test/gif_support/GifFramebufferTest.cpp
  ${converters}/ImageDecoderFactory.cpp
  ${converters}/ImageToFramebufferDecoder.cpp
  ${converters}/PngToFramebufferConverter.cpp
  ${converters}/JpegToFramebufferConverter.cpp
  ${converters}/GifToFramebufferConverter.cpp
  ${converters}/PortraitImageRows.cpp
  ${converters}/PortraitImageWriter.cpp
  ${REPO_ROOT}/lib/Epub/Epub/blocks/ImageBlock.cpp
  ${REPO_ROOT}/lib/GfxRenderer/Bitmap.cpp
  ${REPO_ROOT}/lib/GfxRenderer/BitmapHelpers.cpp
  ${REPO_ROOT}/lib/GfxRenderer/ImagePackedWriter.cpp
  ${REPO_ROOT}/lib/ImageOps/src/BayerDither.cpp
  ${REPO_ROOT}/lib/ImageOps/src/Indexed.cpp
  ${REPO_ROOT}/lib/ImageOps/src/Rgb24.cpp
  ${REPO_ROOT}/lib/ImageOps/src/TilePlanes.cpp)
target_include_directories(ImageCacheReplayTest PRIVATE ${image_test_includes})
target_compile_definitions(ImageCacheReplayTest PRIVATE CROSSPOINT_ACCELERATED_IMAGES=1)
target_link_libraries(ImageCacheReplayTest PRIVATE
  crosspoint_test_common GTest::gtest_main animatedgif_host image_scalar_converters)
gtest_discover_tests(ImageCacheReplayTest)

# JPEGDEC on hostile input, through the readers' file callbacks, under ASan and UBSan.
# Its own JPEGDEC object: image_decoders_host is not sanitized. JPEGDEC reads unaligned
# words on purpose (ALLOWS_UNALIGNED, as on the ESP32), so alignment is not checked.
# NO_SIMD: the scalar IDCT and filter the device runs, not the host's SSE2 ones.
add_executable(JpegdecBoundsTest JpegdecBoundsTest.cpp ${jpeg_src}/JPEGDEC.cpp)
target_include_directories(JpegdecBoundsTest SYSTEM PRIVATE ${jpeg_src})
target_compile_definitions(JpegdecBoundsTest PRIVATE __LINUX__ NO_SIMD)
set(jpegdec_sanitizers -fsanitize=address,undefined -fno-sanitize-recover=all -fno-sanitize=alignment)
target_compile_options(JpegdecBoundsTest PRIVATE ${jpegdec_sanitizers})
target_link_options(JpegdecBoundsTest PRIVATE ${jpegdec_sanitizers})
target_link_libraries(JpegdecBoundsTest PRIVATE GTest::gtest_main)
gtest_discover_tests(JpegdecBoundsTest)
