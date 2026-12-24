#pragma once

// MOBI/AZW/PRC and PDF books are read through an EPUB converted into the book's
// own cache folder (the one Epub::findCachePath() picks for the source file). The
// source path stays the book's identity everywhere else: progress, bookmarks,
// recents and the library index name the source file.
//
// Synced positions are KOReader XPaths into the converted EPUB, under a document id
// derived from the source file's (KOReaderDocumentId), so KOReader reading the file
// natively never gets them. The converter is deterministic: the output depends only on
// the source bytes and the converter version, never on the path or on free memory (a
// conversion that runs short fails instead). Devices running the same
// MobiToEpub/PdfToEpub::VERSION produce identical EPUBs and positions map exactly.
// Across versions an XPath can land elsewhere or fail to resolve, and ProgressMapper
// falls back to the synced percentage.

#include <ConvertResult.h>

#include <cstdint>
#include <string>

namespace bookconvert {

// Makes epubPath a current conversion of sourcePath. A conversion is current when
// cacheDir's tag matches the converter version and the source's size and sampled
// content. Otherwise cacheDir is cleared and the book is converted again; progress is
// only reported in that case. progress.bin survives when only the converter changed.
// On any failure (a read or write error, memory running out, a cancel) no EPUB and no
// tag are left, so the next open converts again.
ConvertResult ensure(const std::string& sourcePath, const std::string& cacheDir, const std::string& epubPath,
                     const ConvertProgress& progress);

#if FREEINK_DEVICE_MURPHY
// The book.epub the earlier Murphy M3 firmware converted sourcePath into
// (EarlierConversion.h), when it is there, readable and made from the source now at
// sourcePath; empty otherwise, and empty while ownEpubPath (this firmware's conversion of
// the source) exists. Reads at most the sampled fingerprint of the source.
std::string earlierConversion(const std::string& sourcePath, const std::string& ownEpubPath);
#endif

}  // namespace bookconvert
