// Command-line driver for the MOBI/PDF -> EPUB converters, run by test_book_conversion.py
// under AddressSanitizer. Every command exits 0 after a clean run, whatever the conversion
// result; a crash or sanitizer report is the only non-zero exit.
#include <BookConvert.h>
#include <HalStorage.h>
#include <ZipFile.h>
#include <ZipWriter.h>
#include <malloc.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <new>
#include <random>
#include <string>
#include <vector>

// Device-like heap. With BOOKCONV_HEAP_BUDGET set, C++ allocations share that many bytes:
// a nothrow allocation past it returns null, and a throwing one aborts, which is what an
// unchecked allocation does on the device (-fno-exceptions). Peak use is reported.
namespace {
size_t heapLive = 0;
size_t heapPeak = 0;
// Nothrow allocations so far, and the one to refuse (failalloc=N), as an allocator out of room would.
int64_t nothrowCalls = 0;
int64_t failNothrowAt = -1;
size_t heapBudget() {
  static const size_t budget =
      std::getenv("BOOKCONV_HEAP_BUDGET") ? std::strtoull(std::getenv("BOOKCONV_HEAP_BUDGET"), nullptr, 10) : SIZE_MAX;
  return budget;
}
void* heapAlloc(const size_t n, const bool nothrow) {
  if (nothrow && ++nothrowCalls == failNothrowAt) return nullptr;
  if (heapLive > heapBudget() || n > heapBudget() - heapLive) {
    if (nothrow) return nullptr;
    std::fprintf(stderr, "DEVICE-ABORT: unchecked allocation of %zu bytes with %zu live\n", n, heapLive);
    std::abort();
  }
  void* p = std::malloc(n ? n : 1);
  if (!p) {
    if (nothrow) return nullptr;
    std::abort();
  }
  heapLive += malloc_usable_size(p);
  if (heapLive > heapPeak) heapPeak = heapLive;
  return p;
}
void heapFree(void* p) {
  if (!p) return;
  heapLive -= malloc_usable_size(p);
  std::free(p);
}
}  // namespace

size_t bookConvHeapAvailable() { return heapLive > heapBudget() ? 0 : heapBudget() - heapLive; }

void* operator new(size_t n) { return heapAlloc(n, false); }
void* operator new[](size_t n) { return heapAlloc(n, false); }
void* operator new(size_t n, const std::nothrow_t&) noexcept { return heapAlloc(n, true); }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { return heapAlloc(n, true); }
void operator delete(void* p) noexcept { heapFree(p); }
void operator delete[](void* p) noexcept { heapFree(p); }
void operator delete(void* p, size_t) noexcept { heapFree(p); }
void operator delete[](void* p, size_t) noexcept { heapFree(p); }

namespace {

const char* resultName(const ConvertResult r) {
  switch (r) {
    case ConvertResult::Ok:
      return "Ok";
    case ConvertResult::Cancelled:
      return "Cancelled";
    case ConvertResult::Drm:
      return "Drm";
    case ConvertResult::NoMemory:
      return "NoMemory";
    case ConvertResult::Unsupported:
      return "Unsupported";
    case ConvertResult::WriteFailed:
      return "WriteFailed";
    case ConvertResult::ReadFailed:
      return "ReadFailed";
  }
  return "?";
}

std::vector<uint8_t> readAll(const char* path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

bool writeAll(const std::string& path, const std::vector<uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(out);
}

struct ProgressLog {
  int last = -1;
  int calls = 0;
  bool monotonic = true;
  int cancelAt = 101;  // percent at which to ask for cancellation
  // Longest stretch without a report (start and end of the conversion included): what the
  // watchdog and the Back key wait through on the device, scaled by its slower CPU and card.
  std::chrono::steady_clock::time_point lastAt = std::chrono::steady_clock::now();
  double maxGapMs = 0;
  // The same in card I/O (bytes read and written), which does not depend on the host's speed.
  int64_t lastIo = 0;
  int64_t maxIoGap = 0;
  void mark() {
    const auto now = std::chrono::steady_clock::now();
    const double gap = std::chrono::duration<double, std::milli>(now - lastAt).count();
    if (gap > maxGapMs) maxGapMs = gap;
    lastAt = now;
    const int64_t io = HalFile::readBytes + HalFile::writeBytes;
    if (io - lastIo > maxIoGap) maxIoGap = io - lastIo;
    lastIo = io;
  }
};

bool onProgress(void* ctx, const int percent) {
  auto* log = static_cast<ProgressLog*>(ctx);
  log->mark();
  if (percent < log->last || percent < 0 || percent > 100) log->monotonic = false;
  log->last = percent;
  log->calls++;
  return percent < log->cancelAt;
}

// Options after the paths: cancel=PERCENT, diskfull=BYTES (the card fills up), failread=N,
// failwrite=N and failalloc=N (that one read, write or nothrow allocation fails), failopen=TEXT
// and failrename=TEXT (opening for write, or renaming to, a path containing TEXT fails).
int convert(const std::string& src, const std::string& cacheDir, const std::string& epub, const int argc, char** argv) {
  ProgressLog log;
  for (int i = 0; i < argc; i++) {
    const std::string opt = argv[i];
    const size_t eq = opt.find('=');
    const std::string key = opt.substr(0, eq);
    const std::string value = eq == std::string::npos ? "" : opt.substr(eq + 1);
    if (key == "cancel") {
      log.cancelAt = std::atoi(value.c_str());
    } else if (key == "diskfull") {
      HalFile::writeBudget = std::atoll(value.c_str());
    } else if (key == "failread") {
      HalFile::failReadAt = std::atoll(value.c_str());
    } else if (key == "failwrite") {
      HalFile::failWriteAt = std::atoll(value.c_str());
    } else if (key == "failalloc") {
      failNothrowAt = std::atoll(value.c_str());
    } else if (key == "failopen") {
      Storage.failWritesContaining = value;
    } else if (key == "failrename") {
      Storage.failRenameContaining = value;
    } else {
      std::fprintf(stderr, "unknown option %s\n", opt.c_str());
      return 64;
    }
  }
  log.lastAt = std::chrono::steady_clock::now();
  const ConvertResult r = bookconvert::ensure(src, cacheDir, epub, ConvertProgress{&onProgress, &log});
  log.mark();
  std::printf(
      "result=%s progress_calls=%d last=%d monotonic=%d reads=%lld read_bytes=%lld writes=%lld peak=%zu "
      "max_gap_ms=%.0f max_io_gap=%lld allocs=%lld\n",
      resultName(r), log.calls, log.last, log.monotonic ? 1 : 0, static_cast<long long>(HalFile::readCalls),
      static_cast<long long>(HalFile::readBytes), static_cast<long long>(HalFile::writeCalls), heapPeak, log.maxGapMs,
      static_cast<long long>(log.maxIoGap), static_cast<long long>(nothrowCalls));
  return 0;
}

// Reads one entry through the firmware's own ZIP reader (lib/ZipFile).
int readZip(const char* epub, const char* entry) {
  size_t size = 0;
  uint8_t* data = ZipFile(epub).readFileToMemory(entry, &size, false);
  if (!data) {
    std::printf("missing\n");
    return 0;
  }
  std::fwrite(data, 1, size, stdout);
  free(data);
  return 0;
}

// Writes six small entries, every other one streamed in two pieces, with write call failAt
// failing. A failed write is sticky: no later call may succeed and the archive must not be finished.
int zipSticky(const char* path, const int failAt) {
  HalFile::failWriteAt = failAt;
  ZipWriter zip;
  if (!zip.begin(path)) return 64;
  const uint8_t data[4] = {1, 2, 3, 4};
  bool failed = false;
  int okAfterFailure = 0;
  const auto call = [&](const bool ok) {
    if (!ok) {
      failed = true;
    } else if (failed) {
      okAfterFailure++;
    }
  };
  for (int i = 0; i < 6; i++) {
    char name[16];
    std::snprintf(name, sizeof(name), "f%d", i);
    if (i % 2 == 0) {
      call(zip.addFile(name, data, sizeof(data)));
    } else {
      call(zip.beginEntry(name));
      call(zip.writeEntry(data, 2));
      call(zip.writeEntry(data + 2, 2));
      call(zip.endEntry());
    }
  }
  const bool finished = zip.finish();
  std::printf("failed=%d ok_after_failure=%d finished=%d\n", failed ? 1 : 0, okAfterFailure, finished ? 1 : 0);
  return 0;
}

// Feeds mutated copies of a valid book to the converter: truncations, byte flips and
// overwritten header words. Only a crash or sanitizer report fails this command.
int fuzz(const char* srcPath, const std::string& workDir, const int iterations, const unsigned seed) {
  const auto original = readAll(srcPath);
  const std::string ext = std::strrchr(srcPath, '.');
  std::mt19937 rng(seed);
  int counts[7] = {};
  int kept = 0;
  for (int it = 0; it < iterations; it++) {
    std::vector<uint8_t> bytes = original;
    switch (rng() % 4) {
      case 0:  // truncate
        bytes.resize(rng() % (bytes.size() + 1));
        break;
      case 1:  // random byte flips
        for (int k = 0, n = 1 + rng() % 16; k < n && !bytes.empty(); k++)
          bytes[rng() % bytes.size()] ^= 1u << (rng() % 8);
        break;
      case 2:  // big-endian word overwrite inside the first 512 bytes (headers, record table)
        for (int k = 0, n = 1 + rng() % 4; k < n && bytes.size() >= 4; k++) {
          const size_t at = rng() % std::min<size_t>(bytes.size() - 3, 512);
          const uint32_t v = (rng() % 2) ? 0xFFFFFFFFu : rng();
          for (int b = 0; b < 4; b++) bytes[at + b] = static_cast<uint8_t>(v >> (24 - 8 * b));
        }
        break;
      default:  // random bytes overwritten anywhere
        for (int k = 0, n = 1 + rng() % 64; k < n && !bytes.empty(); k++) bytes[rng() % bytes.size()] = rng();
        break;
    }
    const std::string src = workDir + "/fuzz" + ext;
    const std::string cache = workDir + "/cache";
    writeAll(src, bytes);
    Storage.removeDir(cache.c_str());
    const ConvertResult r = bookconvert::ensure(src, cache, cache + "/converted.epub", ConvertProgress{});
    counts[static_cast<int>(r)]++;
    if (r != ConvertResult::Ok && Storage.exists((cache + "/converted.epub").c_str())) {
      std::printf("leftover-epub after %s at iteration %d\n", resultName(r), it);
      return 0;
    }
    if (Storage.exists((cache + "/converted.epub.tmp").c_str())) {
      std::printf("leftover-tmp at iteration %d\n", it);
      return 0;
    }
    // Keep a sample of successful conversions for the caller to validate.
    if (r == ConvertResult::Ok && kept < 40 && it % 7 == 0) {
      Storage.rename((cache + "/converted.epub").c_str(),
                     (workDir + "/ok_" + std::to_string(kept++) + ".epub").c_str());
    }
  }
  std::printf("fuzz-done");
  for (int i = 0; i < 7; i++) std::printf(" %s=%d", resultName(static_cast<ConvertResult>(i)), counts[i]);
  std::printf("\n");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string cmd = argc > 1 ? argv[1] : "";
  if (cmd == "convert" && argc >= 5) return convert(argv[2], argv[3], argv[4], argc - 5, argv + 5);
  if (cmd == "readzip" && argc == 4) return readZip(argv[2], argv[3]);
  if (cmd == "zipsticky" && argc == 4) return zipSticky(argv[2], std::atoi(argv[3]));
  if (cmd == "fuzz" && argc == 6) return fuzz(argv[2], argv[3], std::atoi(argv[4]), std::strtoul(argv[5], nullptr, 10));
  std::fprintf(stderr,
               "usage: %s convert SRC CACHE EPUB [OPTION=VALUE...] | readzip EPUB ENTRY |\n"
               "       zipsticky ZIP FAILING_WRITE | fuzz SRC WORKDIR ITERATIONS SEED\n",
               argv[0]);
  return 64;
}
