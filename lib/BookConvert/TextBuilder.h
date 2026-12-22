#pragma once

#include <Memory.h>

#include <cstddef>
#include <cstring>
#include <memory>
#include <string>

// Text measured before it is built, for the converters' package files (content.opf,
// toc.ncx): build(sink) runs twice, first to count the bytes and then to write them into
// one buffer of exactly that size. Nothing grows, so nothing can abort on OOM, and the peak
// is the document itself rather than the doubling of a std::string.
class TextSink {
 public:
  explicit TextSink(char* dst = nullptr) : p(dst) {}
  void add(const char* s, const size_t len) {
    if (p) memcpy(p + n, s, len);
    n += len;
  }
  void add(const char* s) { add(s, strlen(s)); }
  void add(const std::string& s) { add(s.data(), s.size()); }
  size_t size() const { return n; }

 private:
  char* p;
  size_t n = 0;
};

// Null when the buffer cannot be allocated.
template <typename Build>
std::unique_ptr<char[]> buildText(const Build& build, size_t& len) {
  TextSink count;
  build(count);
  len = count.size();
  auto buf = makeUniqueNoThrow<char[]>(len ? len : 1);
  if (!buf) return nullptr;
  TextSink out(buf.get());
  build(out);
  if (out.size() != len) return nullptr;  // build() must write what it counted
  return buf;
}
