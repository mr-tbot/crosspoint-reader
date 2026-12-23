#pragma once

#include <cstddef>
#include <cstdint>

// Outcome of converting a MOBI or PDF book into an EPUB.
enum class ConvertResult : uint8_t {
  Ok,
  Cancelled,    // the progress callback asked to stop
  Drm,          // encrypted source; never converted
  NoMemory,     // an allocation the conversion needs was refused
  Unsupported,  // not a readable MOBI/PDF, KF8-only, or nothing to extract
  WriteFailed,  // SD write failed
  ReadFailed,   // SD read failed
};

// Card I/O between two progress reports, at most: the watchdog and the Back key wait through it.
constexpr size_t PROGRESS_IO_BYTES = 256 * 1024;

// Reports conversion progress (0-100). Returning false cancels the conversion.
// The callback is also where the caller yields to other tasks and feeds the watchdog.
struct ConvertProgress {
  bool (*fn)(void* ctx, int percent) = nullptr;
  void* ctx = nullptr;

  bool report(const int percent) const { return !fn || fn(ctx, percent); }
};
