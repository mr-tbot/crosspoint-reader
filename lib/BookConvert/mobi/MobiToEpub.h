#pragma once

// MOBI -> EPUB converter. Turns a DRM-free MOBI6 book into a minimal EPUB2 that
// the EPUB reader opens like any other book.
//
// The tidy pass rewrites MOBI's HTML-3.2-like markup into well-formed XHTML
// (expat downstream is strict): tag whitelist with auto-close, void-element
// self-closing, attribute quoting, named-entity -> numeric mapping, cp1252 ->
// UTF-8 transcoding, <mbp:pagebreak> chapter splits, and recindex image
// extraction (stored as they are). Unknown tags are stripped; their text is kept.
// It reads the text one record at a time, so its memory does not depend on the
// length of the book (docs/file-formats.md, "Conversion memory").

#include <ConvertResult.h>

#include <cstdint>
#include <string>

class MobiToEpub {
 public:
  // Bump whenever the emitted EPUB changes. Synced reading positions are XPaths into
  // this EPUB, so they map exactly only between devices that run the same version.
  static constexpr uint32_t VERSION = 6;

  // Writes the EPUB to epubPath. bookId is written as the package identifier, and
  // chapters receives the number of spine items. On failure epubPath may hold a
  // partial file; the caller removes it.
  static ConvertResult convert(const std::string& mobiPath, const std::string& epubPath, uint32_t bookId,
                               const ConvertProgress& progress, uint32_t& chapters);
};
