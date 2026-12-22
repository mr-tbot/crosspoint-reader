// Command-line driver for the MOBI/PDF -> EPUB converters, run by test_book_conversion.py
// under AddressSanitizer. Every command exits 0 after a clean run, whatever the conversion
// result; a crash or sanitizer report is the only non-zero exit.
#include <BookConvert.h>
#include <HalStorage.h>
#include <ZipFile.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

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
};

bool onProgress(void* ctx, const int percent) {
  auto* log = static_cast<ProgressLog*>(ctx);
  if (percent < log->last || percent < 0 || percent > 100) log->monotonic = false;
  log->last = percent;
  log->calls++;
  return percent < log->cancelAt;
}

int convert(const std::string& src, const std::string& cacheDir, const std::string& epub, const int cancelAt) {
  ProgressLog log;
  log.cancelAt = cancelAt;
  const ConvertResult r = bookconvert::ensure(src, cacheDir, epub, ConvertProgress{&onProgress, &log});
  std::printf("result=%s progress_calls=%d last=%d monotonic=%d\n", resultName(r), log.calls, log.last,
              log.monotonic ? 1 : 0);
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

// Feeds mutated copies of a valid book to the converter: truncations, byte flips and
// overwritten header words. Only a crash or sanitizer report fails this command.
int fuzz(const char* srcPath, const std::string& workDir, const int iterations, const unsigned seed) {
  const auto original = readAll(srcPath);
  const std::string ext = std::strrchr(srcPath, '.');
  std::mt19937 rng(seed);
  int counts[6] = {};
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
  for (int i = 0; i < 6; i++) std::printf(" %s=%d", resultName(static_cast<ConvertResult>(i)), counts[i]);
  std::printf("\n");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string cmd = argc > 1 ? argv[1] : "";
  if (cmd == "convert" && argc == 5) return convert(argv[2], argv[3], argv[4], 101);
  if (cmd == "cancel" && argc == 6) return convert(argv[2], argv[3], argv[4], std::atoi(argv[5]));
  if (cmd == "diskfull" && argc == 6) {
    HalFile::writeBudget = std::atoll(argv[5]);
    return convert(argv[2], argv[3], argv[4], 101);
  }
  if (cmd == "readzip" && argc == 4) return readZip(argv[2], argv[3]);
  if (cmd == "fuzz" && argc == 6) return fuzz(argv[2], argv[3], std::atoi(argv[4]), std::strtoul(argv[5], nullptr, 10));
  std::fprintf(stderr,
               "usage: %s convert SRC CACHE EPUB | cancel SRC CACHE EPUB PERCENT | diskfull SRC CACHE EPUB BYTES |\n"
               "       readzip EPUB ENTRY | fuzz SRC WORKDIR ITERATIONS SEED\n",
               argv[0]);
  return 64;
}
