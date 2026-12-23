add_executable(FwUpdateTest
  FwUpdateTest.cpp
  ${REPO_ROOT}/lib/FwUpdate/FwUpdate.cpp
  ${REPO_ROOT}/lib/JsonParser/FwManifestParser.cpp
  ${REPO_ROOT}/freeink-sdk/libs/network/JsonSax/src/StreamingJsonParser.cpp
)
target_include_directories(FwUpdateTest PRIVATE
  ${REPO_ROOT}/lib/FwUpdate
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/freeink-sdk/libs/network/JsonSax/include
)
target_link_libraries(FwUpdateTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(FwUpdateTest)

# The signature check runs on the same wolfCrypt release the firmware pins
# (wolfssl/Arduino-wolfSSL @ 5.7.2 in platformio.ini), built for the host.
FetchContent_Declare(wolfssl
  GIT_REPOSITORY https://github.com/wolfSSL/wolfssl.git
  GIT_TAG v5.7.2-stable
  GIT_SHALLOW TRUE)
set(WOLFSSL_EXAMPLES no CACHE STRING "" FORCE)
set(WOLFSSL_CRYPT_TESTS no CACHE STRING "" FORCE)
set(WOLFSSL_INSTALL no CACHE STRING "" FORCE)
set(WOLFSSL_ECC yes CACHE STRING "" FORCE)
set(WOLFSSL_BASE64_ENCODE yes CACHE STRING "" FORCE)
set(WOLFSSL_CRYPT_ONLY yes CACHE STRING "" FORCE)
set(BUILD_SHARED_LIBS OFF)
# wolfSSL builds itself with -Werror; newer host compilers warn in its sources.
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wno-error")
FetchContent_MakeAvailable(wolfssl)
# Its CMake drops the TLS sources for CRYPT_ONLY but does not define this.
target_compile_definitions(wolfssl PUBLIC WOLFCRYPT_ONLY)

add_executable(FwSignatureTest
  FwSignatureTest.cpp
  ${REPO_ROOT}/lib/FwUpdate/FwSignature.cpp
  ${REPO_ROOT}/lib/FwUpdate/FwUpdate.cpp
  ${REPO_ROOT}/freeink-sdk/libs/network/JsonSax/src/StreamingJsonParser.cpp
)
target_include_directories(FwSignatureTest PRIVATE
  ${REPO_ROOT}/lib/FwUpdate
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/freeink-sdk/libs/network/JsonSax/include
)
target_link_libraries(FwSignatureTest PRIVATE crosspoint_test_common wolfssl GTest::gtest_main)
gtest_discover_tests(FwSignatureTest)
