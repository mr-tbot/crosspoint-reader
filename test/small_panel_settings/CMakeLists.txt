# Same declaration as test/plugin_event_budget: ArduinoJson 7.4.2 as pinned in platformio.ini, headers only.
FetchContent_Declare(arduinojson GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.4.2
                     SOURCE_SUBDIR no-build)
FetchContent_MakeAvailable(arduinojson)

# The reader-font rules of a small-panel build (Murphy M3, T-Deck Pro).
add_executable(SmallPanelSettingsTest
  SmallPanelSettingsTest.cpp
  ${REPO_ROOT}/src/ReaderFontSizes.cpp
  ${REPO_ROOT}/lib/EpdFont/SdCardFontRegistry.cpp
)
target_compile_definitions(SmallPanelSettingsTest PRIVATE
  CROSSPOINT_SMALL_PANEL=1
  MURPHY_SETTINGS_FILE="${CMAKE_CURRENT_SOURCE_DIR}/murphy-m3-settings.json"
)
target_include_directories(SmallPanelSettingsTest PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/test/library_builder/stubs
)
target_include_directories(SmallPanelSettingsTest SYSTEM PRIVATE ${arduinojson_SOURCE_DIR}/src)
target_link_libraries(SmallPanelSettingsTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(SmallPanelSettingsTest)

# The Murphy M3's shared OK/power key: Back on a released hold (lib/hal/SharedKeyBack.h).
add_executable(SharedKeyBackTest SharedKeyBackTest.cpp)
target_include_directories(SharedKeyBackTest PRIVATE ${REPO_ROOT}/lib/hal)
target_link_libraries(SharedKeyBackTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(SharedKeyBackTest)
