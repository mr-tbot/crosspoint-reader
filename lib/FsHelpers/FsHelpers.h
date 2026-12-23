#pragma once
#include <WString.h>

#include <string>
#include <string_view>
#include <vector>

// MOBI and PDF books are converted on the device into an EPUB built from a whole-book
// buffer (lib/BookConvert), so they are offered only on boards with PSRAM.
#ifdef BOARD_HAS_PSRAM
#define CROSSPOINT_BOOK_CONVERSION 1
#else
#define CROSSPOINT_BOOK_CONVERSION 0
#endif

namespace FsHelpers {

std::string decodeUriEscapes(const std::string& path);

std::string normalisePath(const std::string& path);

// normalisePath() for a path in a web request: always absolute, "/" for the root.
inline String normalizeWebPath(const String& path) { return String(("/" + normalisePath(path.c_str())).c_str()); }

// Locale-independent equality: folds ASCII A-Z only; other bytes compare exactly.
bool equalsIgnoreAsciiCase(std::string_view lhs, std::string_view rhs);

// Numeric-aware, case-insensitive comparison ("2" < "10"). Returns true when str1 orders
// before str2. Same ordering sortFileList applies within the file/directory groups.
bool naturalLess(const std::string& str1, const std::string& str2);

void sortFileList(std::vector<std::string>& strs);

/**
 * Check if the given filename ends with the specified extension (case-insensitive).
 */
bool checkFileExtension(std::string_view fileName, const char* extension);
inline bool checkFileExtension(const String& fileName, const char* extension) {
  return checkFileExtension(std::string_view{fileName.c_str(), fileName.length()}, extension);
}

// Check for either .jpg or .jpeg extension (case-insensitive)
bool hasJpgExtension(std::string_view fileName);
inline bool hasJpgExtension(const String& fileName) {
  return hasJpgExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .png extension (case-insensitive)
bool hasPngExtension(std::string_view fileName);
inline bool hasPngExtension(const String& fileName) {
  return hasPngExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .bmp extension (case-insensitive)
bool hasBmpExtension(std::string_view fileName);

bool hasImageExtension(std::string_view fileName);

// Audio the player opens: .mp3 .wav .flac .m4a .aac .ogg .opus (case-insensitive)
bool hasAudioExtension(std::string_view fileName);

// Check for .gif extension (case-insensitive)
bool hasGifExtension(std::string_view fileName);
inline bool hasGifExtension(const String& fileName) {
  return hasGifExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .epub extension (case-insensitive)
bool hasEpubExtension(std::string_view fileName);
inline bool hasEpubExtension(const String& fileName) {
  return hasEpubExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for either .xtc or .xtch extension (case-insensitive)
bool hasXtcExtension(std::string_view fileName);

// Check for .txt extension (case-insensitive)
bool hasTxtExtension(std::string_view fileName);
inline bool hasTxtExtension(const String& fileName) {
  return hasTxtExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .md extension (case-insensitive)
bool hasMarkdownExtension(std::string_view fileName);

// .mobi, .azw, .azw3 or .prc (case-insensitive)
bool hasMobiExtension(std::string_view fileName);
inline bool hasMobiExtension(const String& fileName) {
  return hasMobiExtension(std::string_view{fileName.c_str(), fileName.length()});
}
// .pdf (case-insensitive)
bool hasPdfExtension(std::string_view fileName);
// MOBI or PDF where CROSSPOINT_BOOK_CONVERSION is on; always false without it.
inline bool hasConvertibleBookExtension(std::string_view fileName) {
  return CROSSPOINT_BOOK_CONVERSION && (hasMobiExtension(fileName) || hasPdfExtension(fileName));
}

// EPUB, TXT and Markdown, plus convertible MOBI and PDF.
bool hasReflowableBookExtension(std::string_view fileName);

// Check for .css extension (case-insensitive)
bool hasCssExtension(std::string_view fileName);
std::string extractFolderPath(const std::string& filePath);
std::string getFileNameWithoutExtension(std::string_view filePath);

// Rejects an empty component, one containing '/' or '\', or the exact components
// "." and "..", so a single filename/folder-name argument can never be used to
// escape the directory it is placed into. Names like "volume..2.epub" or
// "notes...txt" that merely contain ".." are accepted.
bool isSafePathComponent(std::string_view name);
inline bool isSafePathComponent(const String& name) {
  return isSafePathComponent(std::string_view{name.c_str(), name.length()});
}

/**
 * Sanitize a filename/path component for FAT32 in a caller-provided buffer.
 * Replaces invalid path characters, spaces, and control characters with '-'.
 */
void sanitizePathComponentForFat32(const char* input, char* output, size_t maxLen);

}  // namespace FsHelpers
