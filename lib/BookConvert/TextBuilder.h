#pragma once

#include <ConvertResult.h>
#include <Memory.h>
#include <ZipWriter.h>

#include <cstddef>
#include <cstring>
#include <memory>
#include <string>

// Package files (content.opf, toc.ncx) streamed into the EPUB: build(sink) runs once and the
// sink passes its text to the ZIP entry through a small buffer, reporting progress at `percent`
// every PROGRESS_IO_BYTES. With thousands of chapters each file can pass a megabyte; it is never
// held whole.
class TextSink {
 public:
  static constexpr size_t CHUNK = 4096;

  TextSink(ZipWriter& zip, char* buf, const ConvertProgress& progress, const int percent)
      : zip(zip), buf(buf), progress(progress), percent(percent) {}

  void add(const char* s, size_t len) {
    while (len && result == ConvertResult::Ok) {
      const size_t k = len < CHUNK - used ? len : CHUNK - used;
      memcpy(buf + used, s, k);
      used += k;
      s += k;
      len -= k;
      if (used == CHUNK) flush();
    }
  }
  void add(const char* s) { add(s, strlen(s)); }
  void add(const std::string& s) { add(s.data(), s.size()); }

  // Writes what is buffered. Ok, or why the text could not be written.
  ConvertResult flush() {
    if (result != ConvertResult::Ok || used == 0) return result;
    if (!zip.writeEntry(reinterpret_cast<const uint8_t*>(buf), used)) {
      result = ConvertResult::WriteFailed;
    } else if ((sinceReport += used) >= PROGRESS_IO_BYTES) {
      sinceReport = 0;
      if (!progress.report(percent)) result = ConvertResult::Cancelled;
    }
    used = 0;
    return result;
  }

 private:
  ZipWriter& zip;
  char* buf;
  const ConvertProgress& progress;
  int percent;
  size_t used = 0;
  size_t sinceReport = 0;
  ConvertResult result = ConvertResult::Ok;
};

// Writes ZIP entry `name` with the text build(TextSink&) adds. Ok, Cancelled, NoMemory or
// WriteFailed (the ZipWriter is failed then).
template <typename Build>
ConvertResult writeTextEntry(ZipWriter& zip, const char* name, const Build& build, const ConvertProgress& progress,
                             const int percent) {
  auto buf = makeUniqueNoThrow<char[]>(TextSink::CHUNK);
  if (!buf) return ConvertResult::NoMemory;
  if (!zip.beginEntry(name)) return ConvertResult::WriteFailed;
  TextSink sink(zip, buf.get(), progress, percent);
  build(sink);
  const ConvertResult written = sink.flush();
  if (written != ConvertResult::Ok) return written;
  if (!zip.endEntry()) return zip.outOfMemory() ? ConvertResult::NoMemory : ConvertResult::WriteFailed;
  return ConvertResult::Ok;
}
