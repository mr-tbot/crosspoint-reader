# The home menu's row order (src/activities/home/HomeMenuIndex.h), as other boards
# build it and as the Murphy M3 builds it with its Recent Books and Audio rows.
add_executable(HomeMenuIndexTest HomeMenuIndexTest.cpp)
target_include_directories(HomeMenuIndexTest PRIVATE ${REPO_ROOT}/src)
target_link_libraries(HomeMenuIndexTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(HomeMenuIndexTest)

add_executable(HomeMenuIndexMurphyTest HomeMenuIndexTest.cpp)
target_include_directories(HomeMenuIndexMurphyTest PRIVATE ${REPO_ROOT}/src)
target_compile_definitions(HomeMenuIndexMurphyTest PRIVATE FREEINK_DEVICE_MURPHY=1 CROSSPOINT_AUDIO_PLAYER=1)
target_link_libraries(HomeMenuIndexMurphyTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(HomeMenuIndexMurphyTest TEST_PREFIX "Murphy.")
