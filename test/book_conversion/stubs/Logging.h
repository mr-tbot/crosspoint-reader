#pragma once
#include <cstdio>
#include <cstdlib>

// Set BOOKCONV_LOG=1 to see the converters' log lines.
inline bool bookConvLogEnabled() {
  static const bool enabled = std::getenv("BOOKCONV_LOG") != nullptr;
  return enabled;
}
#define BOOKCONV_LOG_LINE(level, tag, ...)           \
  do {                                               \
    if (bookConvLogEnabled()) {                      \
      std::fprintf(stderr, "[%s] %s: ", level, tag); \
      std::fprintf(stderr, __VA_ARGS__);             \
      std::fputc('\n', stderr);                      \
    }                                                \
  } while (0)
#define LOG_ERR(tag, ...) BOOKCONV_LOG_LINE("ERR", tag, __VA_ARGS__)
#define LOG_INF(tag, ...) BOOKCONV_LOG_LINE("INF", tag, __VA_ARGS__)
#define LOG_DBG(tag, ...) BOOKCONV_LOG_LINE("DBG", tag, __VA_ARGS__)
