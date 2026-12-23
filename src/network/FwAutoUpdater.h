#pragma once

#if TBOT_FW_OTA

#include <FwUpdate.h>

#include <cstddef>
#include <cstdint>
#include <string>

// Automatic firmware update from TBOT's signed manifest (contract v1 in
// docs/fw-auto-update.md). Murphy installs into its other app slot; the
// Launcher builds hand the verified image on the SD card to the updater app.
class FwAutoUpdater {
 public:
  // Persisted in APP_STATE.fwStatus: keep the numbers.
  enum class Status : uint8_t {
    None = 0,
    UpToDate = 1,
    Available = 2,
    Installed = 3,
    WaitsForUpdater = 4,
    NeedsReinstall = 5,
    LowBattery = 6,
    Failed = 7,
    UpdaterFailed = 8,
  };

  using ProgressCallback = void (*)(void* ctx);

  // Wi-Fi must be up. Fetches and verifies the manifest; Available means
  // install() has an entry to work on.
  Status check();
  // Downloads, verifies and installs the entry check() found. Returns
  // Installed on Murphy (the new slot boots on the next reset). On a Launcher
  // build a successful handoff restarts into the updater and never returns.
  Status install(ProgressCallback onProgress = nullptr, void* ctx = nullptr);

  const char* getLatestVersion() const { return entry.version; }
  size_t getProcessedSize() const { return processedSize; }
  size_t getTotalSize() const { return totalSize; }

  // Boot: read the updater's /update/result.json, if any, into APP_STATE.
  static void onBoot();
  // Sleep path: setting on, 6 hours since the last check, and enough battery.
  static bool automaticCheckDue();
  // Sleep path, Wi-Fi up: check, and install whatever check() finds.
  static void runAutomatic();
  // Records the outcome shown in the settings screen.
  static void recordStatus(Status status);
  // Text for the settings screen and the Check now screen, or nullptr for None.
  static const char* statusText(Status status);
  static const char* lastStatusText();

 private:
  bool verifyImageFile(const char* path);
  bool download(const std::string& path, ProgressCallback onProgress, void* ctx);
  Status handOver(const char* imagePath);

  fwupdate::Entry entry;
  // Set only when check() verified `entry`; install() refuses anything else.
  bool verified = false;
  // runAutomatic(): stops as soon as "Automatic updates" is turned off.
  bool automatic = false;
  // The last check() or install() met a 429 or a cut download.
  bool retrySoon = false;
  size_t processedSize = 0;
  size_t totalSize = 0;
};

#endif
