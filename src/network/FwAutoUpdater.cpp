#include "FwAutoUpdater.h"

#if TBOT_FW_OTA && !(FREEINK_DEVICE_MURPHY || FREEINK_DEVICE_LILYGO || FREEINK_DEVICE_TDECK_PRO_V10)
#error "TBOT_FW_OTA is wired for the Murphy, T5 S3 and T-Deck Pro V1.0 builds only"
#endif

// The outer board check lets scripts/gen_i18n.py leave this feature's strings
// out of other boards' builds: it cannot evaluate TBOT_FW_OTA.
#if FREEINK_DEVICE_MURPHY || FREEINK_DEVICE_LILYGO || FREEINK_DEVICE_TDECK_PRO_V10
#if TBOT_FW_OTA

// clang-format off
// HttpDownloader.h pulls Arduino/SdFat, whose macros collide with lwip's
// ip4_addr.h unless seen first (as in OtaUpdater.cpp).
#include "HttpDownloader.h"
#include <Arduino.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_image_format.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
// clang-format on
#include <FwManifestParser.h>
#include <FwSignature.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <I18n.h>
#include <TrustedTime.h>
#include <mbedtls/sha256.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "FirmwareFlasher.h"

#ifndef TBOT_FW_BOARD
#error "TBOT_FW_OTA needs TBOT_FW_BOARD (the board id of the update contract)"
#endif
#ifndef TBOT_FW_BUILD
#error "TBOT_FW_BUILD is missing: scripts/git_branch.py passes the commit time for TBOT_FW_OTA builds"
#endif
// The updater app's board id; differs from TBOT_FW_BOARD on the T-Deck Pro.
#ifndef TBOT_FW_UPDATER_BOARD
#define TBOT_FW_UPDATER_BOARD TBOT_FW_BOARD
#endif

#define FW_STRINGIFY_(x) #x
#define FW_STRINGIFY(x) FW_STRINGIFY_(x)

// Read from the .bin by the release tool and by the updater. onBoot() logs it,
// which keeps the linker from dropping it.
extern const char TBOT_FW_MARKER[];
__attribute__((used)) const char TBOT_FW_MARKER[] =
    "TBOTFW1|" TBOT_FW_BOARD "|crosspoint|" CROSSPOINT_VERSION "|" FW_STRINGIFY(TBOT_FW_BUILD) "|";

namespace {

constexpr char APP_ID[] = "crosspoint";
constexpr char UPDATE_DIR[] = "/update";
constexpr char RESULT_PATH[] = "/update/result.json";
constexpr uint64_t OWN_BUILD = TBOT_FW_BUILD;
constexpr size_t CHUNK = 4096;

std::string baseUrl() {
  std::string url = SETTINGS.fwUpdateUrl;
  if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0) return "";
  if (url.back() != '/') url += '/';
  return url;
}

std::string imagePath(const fwupdate::Entry& e) { return std::string(UPDATE_DIR) + "/" + e.file; }

// The slot a new image goes into: the other app slot on Murphy, our own slot
// (written by the updater app) under Launcher.
const esp_partition_t* installSlot() {
#if CROSSPOINT_HOSTED_APP
  return esp_ota_get_running_partition();
#else
  const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
  return next == esp_ota_get_running_partition() ? nullptr : next;
#endif
}

bool powerAllowsInstall() {
  uint16_t battery = 0;
  const bool known = powerManager.readBatteryPercentage(battery);
  const bool external = gpio.isUsbConnected();
  if (fwupdate::powerAllowsInstall(known, battery, external)) return true;
  LOG_INF("FWUP", "No update: battery %s%u%%, external power %s", known ? "" : "unknown ", battery,
          external ? "yes" : "no");
  return false;
}

#if CROSSPOINT_HOSTED_APP
// The updater app: another OTA-subtype app partition whose image carries the
// marker TBOTFW1|<updater board>|updater|.
bool holdsUpdater(const esp_partition_t* p, uint8_t* buf) {
  const esp_partition_pos_t pos{p->address, p->size};
  esp_image_metadata_t meta{};
  if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &meta) != ESP_OK) return false;
  fwupdate::MarkerScanner scanner;
  for (size_t offset = 0; offset < meta.image_len; offset += CHUNK) {
    const size_t len = std::min<size_t>(CHUNK, meta.image_len - offset);
    if (esp_partition_read(p, offset, buf, len) != ESP_OK) return false;
    scanner.feed(buf, len);
  }
  return scanner.count() == 1 && strcmp(scanner.first().board, TBOT_FW_UPDATER_BOARD) == 0 &&
         strcmp(scanner.first().app, "updater") == 0;
}

const esp_partition_t* findUpdaterPartition(const esp_partition_t* running) {
  auto buf = makeUniqueNoThrow<uint8_t[]>(CHUNK);
  if (!buf) {
    LOG_ERR("FWUP", "OOM: %u byte scan buffer", static_cast<unsigned>(CHUNK));
    return nullptr;
  }
  esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, nullptr);
  while (it) {
    const esp_partition_t* p = esp_partition_get(it);
    const bool ota = p->subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_MIN && p->subtype <= ESP_PARTITION_SUBTYPE_APP_OTA_MAX;
    if (ota && p->address != running->address && holdsUpdater(p, buf.get())) {
      esp_partition_iterator_release(it);
      return p;
    }
    it = esp_partition_next(it);  // releases the iterator at the end
  }
  return nullptr;
}
#endif

}  // namespace

FwAutoUpdater::Status FwAutoUpdater::check() {
  verified = false;
  const std::string base = baseUrl();
  if (base.empty()) {
    LOG_ERR("FWUP", "Update server is not an http(s) URL: %s", SETTINGS.fwUpdateUrl);
    return Status::Failed;
  }
  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("FWUP", "Not enough heap for TLS: %u free, %u max block", static_cast<unsigned>(ESP.getFreeHeap()),
            static_cast<unsigned>(ESP.getMaxAllocHeap()));
    return Status::Failed;
  }
  // Heap: the parser embeds the 2 KB JSON token buffer.
  auto parser = makeUniqueNoThrow<FwManifestParser>(TBOT_FW_BOARD, APP_ID);
  if (!parser) {
    LOG_ERR("FWUP", "OOM: %u byte manifest parser", static_cast<unsigned>(sizeof(FwManifestParser)));
    return Status::Failed;
  }
  size_t received = 0;
  const bool fetched = HttpDownloader::fetchUrl(base + "manifest.json", [&](const uint8_t* data, const size_t len) {
    received += len;
    if (received > fwupdate::MAX_MANIFEST_BYTES) return false;
    parser->feed(reinterpret_cast<const char*>(data), len);
    return true;
  });
  if (!fetched || received > fwupdate::MAX_MANIFEST_BYTES) {
    LOG_ERR("FWUP", "Manifest fetch failed: HTTP %d, %u bytes", HttpDownloader::lastStatus(),
            static_cast<unsigned>(received));
    return Status::Failed;
  }
  switch (parser->finish(entry)) {
    case FwManifestParser::Result::NoEntry:
      LOG_INF("FWUP", "Manifest has no entry for %s/%s", TBOT_FW_BOARD, APP_ID);
      return Status::UpToDate;
    case FwManifestParser::Result::Malformed:
      LOG_ERR("FWUP", "Manifest is malformed");
      return Status::Failed;
    case FwManifestParser::Result::Found:
      break;
  }

  const bool signatureOk = fwupdate::verifyEntrySignature(entry, fwupdate::RELEASE_PUBLIC_KEY);
  const esp_partition_t* slot = installSlot();
  const auto verdict = fwupdate::decide(entry, signatureOk, OWN_BUILD, APP_STATE.fwFailedBuild, slot ? slot->size : 0);
  LOG_INF("FWUP", "Manifest: build %llu (%s), own build %llu, verdict %u", static_cast<unsigned long long>(entry.build),
          entry.version, static_cast<unsigned long long>(OWN_BUILD), static_cast<unsigned>(verdict));
  switch (verdict) {
    case fwupdate::Verdict::NotNewer:
      return Status::UpToDate;
    case fwupdate::Verdict::BadSignature:
      LOG_ERR("FWUP", "Manifest entry signature does not verify");
      return Status::Failed;
    case fwupdate::Verdict::FailedBefore:
      return Status::UpdaterFailed;
    case fwupdate::Verdict::TooLarge:
      LOG_ERR("FWUP", "Image of %u bytes does not fit the %u byte slot", static_cast<unsigned>(entry.size),
              static_cast<unsigned>(slot ? slot->size : 0));
      return Status::NeedsReinstall;
    case fwupdate::Verdict::Install:
      break;
  }
  // A build that found no updater app is not downloaded again; a copy still on
  // the card is handed over once the updater is there.
  if (entry.build == APP_STATE.fwHeldBuild && !Storage.exists(imagePath(entry).c_str())) {
    return Status::WaitsForUpdater;
  }
  verified = true;
  return Status::Available;
}

bool FwAutoUpdater::verifyImageFile(const char* path) {
  HalFile file;
  if (!Storage.openFileForRead("FWUP", path, file)) return false;
  if (file.fileSize() != entry.size) {
    LOG_ERR("FWUP", "%s: %u bytes, manifest says %u", path, static_cast<unsigned>(file.fileSize()),
            static_cast<unsigned>(entry.size));
    file.close();
    return false;
  }
  auto buf = makeUniqueNoThrow<uint8_t[]>(CHUNK);
  if (!buf) {
    LOG_ERR("FWUP", "OOM: %u byte read buffer", static_cast<unsigned>(CHUNK));
    file.close();
    return false;
  }
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, /*is224=*/0);
  fwupdate::MarkerScanner scanner;
  bool readOk = true;
  for (size_t remaining = entry.size; remaining > 0;) {
    const size_t want = std::min(CHUNK, remaining);
    if (file.read(buf.get(), want) != static_cast<int>(want)) {
      readOk = false;
      break;
    }
    mbedtls_sha256_update(&sha, buf.get(), want);
    scanner.feed(buf.get(), want);
    remaining -= want;
  }
  file.close();
  uint8_t digest[32];
  mbedtls_sha256_finish(&sha, digest);
  mbedtls_sha256_free(&sha);
  if (!readOk) {
    LOG_ERR("FWUP", "%s: read failed", path);
    return false;
  }
  char hex[65];
  for (size_t i = 0; i < sizeof(digest); i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
  if (memcmp(hex, entry.sha256, 64) != 0) {
    LOG_ERR("FWUP", "%s: SHA-256 %s does not match the manifest", path, hex);
    return false;
  }
  if (!fwupdate::markerMatches(scanner, TBOT_FW_BOARD, APP_ID, entry.build)) {
    LOG_ERR("FWUP", "%s: marker missing or not %s/%s/%llu", path, TBOT_FW_BOARD, APP_ID,
            static_cast<unsigned long long>(entry.build));
    return false;
  }
  return true;
}

FwAutoUpdater::Status FwAutoUpdater::install(const ProgressCallback onProgress, void* ctx) {
  if (!verified) return Status::Failed;
  if (!powerAllowsInstall()) return Status::LowBattery;
  Storage.mkdir(UPDATE_DIR);
  const std::string path = imagePath(entry);
  processedSize = 0;
  totalSize = entry.size;
  if (!Storage.exists(path.c_str()) || !verifyImageFile(path.c_str())) {
    Storage.remove(path.c_str());
    const std::string staged = path + ".part";
    const auto res = HttpDownloader::downloadToFile(baseUrl() + entry.file, staged,
                                                    [this, onProgress, ctx](const size_t done, size_t) {
                                                      processedSize = done;
                                                      if (onProgress) onProgress(ctx);
                                                    });
    if (res != HttpDownloader::OK) {
      LOG_ERR("FWUP", "Download of %s failed: %d (HTTP %d)", entry.file, static_cast<int>(res),
              HttpDownloader::lastStatus());
      Storage.remove(staged.c_str());
      return Status::Failed;
    }
    if (!verifyImageFile(staged.c_str()) || !Storage.replaceFile(staged.c_str(), path.c_str())) {
      Storage.remove(staged.c_str());
      return Status::Failed;
    }
  }
#if CROSSPOINT_HOSTED_APP
  return handOver(path.c_str());
#else
  struct FlashProgress {
    FwAutoUpdater* self;
    ProgressCallback onProgress;
    void* ctx;
  } progress{this, onProgress, ctx};
  const auto res = firmware_flash::flashFromSdPath(
      path.c_str(),
      [](const size_t written, size_t, void* p) {
        auto* fp = static_cast<FlashProgress*>(p);
        fp->self->processedSize = written;
        if (fp->onProgress) fp->onProgress(fp->ctx);
      },
      &progress);
  Storage.remove(path.c_str());
  if (res != firmware_flash::Result::OK) {
    LOG_ERR("FWUP", "Install of build %llu failed: %s", static_cast<unsigned long long>(entry.build),
            firmware_flash::resultName(res));
    return Status::Failed;
  }
  LOG_INF("FWUP", "Build %llu installed; it starts on the next reset", static_cast<unsigned long long>(entry.build));
  return Status::Installed;
#endif
}

#if CROSSPOINT_HOSTED_APP
FwAutoUpdater::Status FwAutoUpdater::handOver(const char* path) {
  constexpr char JOB_PATH[] = "/update/job.json";
  constexpr char JOB_TMP_PATH[] = "/update/job.json.new";
  const esp_partition_t* running = esp_ota_get_running_partition();
  const esp_partition_t* updater = running ? findUpdaterPartition(running) : nullptr;
  if (!updater) {
    LOG_INF("FWUP", "Build %llu waits on the card: no updater app found", static_cast<unsigned long long>(entry.build));
    APP_STATE.fwHeldBuild = entry.build;
    return Status::WaitsForUpdater;
  }
  const std::string job = fwupdate::jobJson(entry, running->label, path);
  HalFile file;
  if (!Storage.openFileForWrite("FWUP", JOB_TMP_PATH, file)) return Status::Failed;
  const bool written = file.write(reinterpret_cast<const uint8_t*>(job.data()), job.size()) == job.size();
  file.close();
  if (!written || !Storage.replaceFile(JOB_TMP_PATH, JOB_PATH)) {
    LOG_ERR("FWUP", "Could not write %s", JOB_PATH);
    Storage.remove(JOB_TMP_PATH);
    return Status::Failed;
  }
  const esp_err_t err = esp_ota_set_boot_partition(updater);
  if (err != ESP_OK) {
    LOG_ERR("FWUP", "Boot partition %s not set: %s", updater->label, esp_err_to_name(err));
    Storage.remove(JOB_PATH);
    return Status::Failed;
  }
  LOG_INF("FWUP", "Handing build %llu to the updater in %s", static_cast<unsigned long long>(entry.build),
          updater->label);
  APP_STATE.fwHeldBuild = 0;
  APP_STATE.saveToFile();
  esp_restart();
  return Status::Failed;  // not reached
}
#endif

void FwAutoUpdater::onBoot() {
  LOG_INF("FWUP", "%s", TBOT_FW_MARKER);
  if (!Storage.exists(RESULT_PATH)) return;
  std::string text;
  fwupdate::UpdaterResult result;
  const bool parsed = Storage.readFileToString("FWUP", RESULT_PATH, 512, text) &&
                      fwupdate::parseUpdaterResult(text.data(), text.size(), result);
  Status status = Status::Failed;
  if (!parsed) {
    LOG_ERR("FWUP", "Unreadable %s", RESULT_PATH);
  } else if (result.ok && result.build == OWN_BUILD) {
    status = Status::Installed;
  } else if (result.ok) {
    LOG_ERR("FWUP", "Updater reports build %llu, running %llu", static_cast<unsigned long long>(result.build),
            static_cast<unsigned long long>(OWN_BUILD));
  } else {
    LOG_ERR("FWUP", "Updater failed build %llu: %s", static_cast<unsigned long long>(result.build), result.error);
    APP_STATE.fwFailedBuild = result.build;
    status = Status::UpdaterFailed;
  }
  Storage.remove(RESULT_PATH);
  recordStatus(status);
}

bool FwAutoUpdater::automaticCheckDue() {
  if (!SETTINGS.fwAutoUpdate) return false;
  if (!fwupdate::autoCheckDue(trustedtime::trustedNow(), APP_STATE.fwLastCheck)) return false;
  return powerAllowsInstall();
}

void FwAutoUpdater::runAutomatic() {
  FwAutoUpdater updater;
  Status status = updater.check();
  const int64_t now = trustedtime::trustedNow();
  APP_STATE.fwLastCheck = now > 0 ? now : 1;
  if (status == Status::Available) {
    recordStatus(Status::None);  // saves the check time before a Launcher handoff restarts
    status = updater.install();
  }
  recordStatus(status);
}

void FwAutoUpdater::recordStatus(const Status status) {
  APP_STATE.fwStatus = static_cast<uint8_t>(status);
  APP_STATE.saveToFile();
}

const char* FwAutoUpdater::statusText(const Status status) {
  switch (status) {
    case Status::UpToDate:
      return tr(STR_FW_UP_TO_DATE);
    case Status::Installed:
      return tr(STR_FW_INSTALLED);
    case Status::WaitsForUpdater:
      return tr(STR_FW_WAITS_FOR_UPDATER);
    case Status::NeedsReinstall:
      return tr(STR_FW_NEEDS_REINSTALL);
    case Status::LowBattery:
      return tr(STR_FW_LOW_BATTERY);
    case Status::Failed:
      return tr(STR_FW_CHECK_FAILED);
    case Status::UpdaterFailed:
      return tr(STR_FW_UPDATER_FAILED);
    case Status::None:
    case Status::Available:
      break;
  }
  return nullptr;
}

const char* FwAutoUpdater::lastStatusText() { return statusText(static_cast<Status>(APP_STATE.fwStatus)); }

#endif
#endif
