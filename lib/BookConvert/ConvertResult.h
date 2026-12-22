#pragma once

#include <cstdint>

// Outcome of converting a MOBI or PDF book into an EPUB.
enum class ConvertResult : uint8_t {
  Ok,
  Cancelled,    // the progress callback asked to stop
  Drm,          // encrypted source; never converted
  NoMemory,     // a whole-book buffer did not fit
  Unsupported,  // not a readable MOBI/PDF, KF8-only, or nothing to extract
  WriteFailed,  // SD write failed
  ReadFailed,   // SD read failed
};

// Reports conversion progress (0-100). Returning false cancels the conversion.
// The callback is also where the caller yields to other tasks and feeds the watchdog.
struct ConvertProgress {
  bool (*fn)(void* ctx, int percent) = nullptr;
  void* ctx = nullptr;

  bool report(const int percent) const { return !fn || fn(ctx, percent); }
};
