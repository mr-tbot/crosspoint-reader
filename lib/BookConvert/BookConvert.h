#pragma once

// MOBI/AZW/PRC and PDF books are read through an EPUB converted into the book's
// own cache folder (the one Epub::findCachePath() picks for the source file). The
// source path stays the book's identity everywhere else: progress, bookmarks,
// recents, the library index and the sync document id all name the source file.
//
// Synced positions are KOReader XPaths into the converted EPUB. The converter is
// deterministic (the package id comes from the source bytes, not the path), so
// devices running the same MobiToEpub/PdfToEpub::VERSION produce identical EPUBs
// and positions map exactly. Across versions an XPath can land elsewhere or fail to
// resolve, and ProgressMapper falls back to the synced percentage.

#include <ConvertResult.h>

#include <cstdint>
#include <string>

namespace bookconvert {

// Makes epubPath a current conversion of sourcePath. A conversion is current when
// cacheDir's tag matches the converter version and the source's size and sampled
// content. Otherwise cacheDir is cleared except progress.bin and the book is
// converted again; progress is only reported in that case. On any failure no EPUB
// is left at epubPath.
ConvertResult ensure(const std::string& sourcePath, const std::string& cacheDir, const std::string& epubPath,
                     const ConvertProgress& progress);

}  // namespace bookconvert
