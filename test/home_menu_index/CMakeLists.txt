# The home menu's row order (src/activities/home/HomeMenuIndex.h), as other boards
# build it, as the Murphy M3 builds it with the owner's look and its Audio row, and as
# the T5 S3 and T-Deck Pro build the owner's look without an audio player.
add_executable(HomeMenuIndexTest HomeMenuIndexTest.cpp)
target_include_directories(HomeMenuIndexTest PRIVATE ${REPO_ROOT}/src)
target_link_libraries(HomeMenuIndexTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(HomeMenuIndexTest)

add_executable(HomeMenuIndexMurphyTest HomeMenuIndexTest.cpp)
target_include_directories(HomeMenuIndexMurphyTest PRIVATE ${REPO_ROOT}/src)
target_compile_definitions(HomeMenuIndexMurphyTest PRIVATE CROSSPOINT_OWNER_LOOK=1 CROSSPOINT_AUDIO_PLAYER=1)
target_link_libraries(HomeMenuIndexMurphyTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(HomeMenuIndexMurphyTest TEST_PREFIX "Murphy.")

add_executable(HomeMenuIndexOwnerNoAudioTest HomeMenuIndexTest.cpp)
target_include_directories(HomeMenuIndexOwnerNoAudioTest PRIVATE ${REPO_ROOT}/src)
target_compile_definitions(HomeMenuIndexOwnerNoAudioTest PRIVATE CROSSPOINT_OWNER_LOOK=1)
target_link_libraries(HomeMenuIndexOwnerNoAudioTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(HomeMenuIndexOwnerNoAudioTest TEST_PREFIX "OwnerNoAudio.")
