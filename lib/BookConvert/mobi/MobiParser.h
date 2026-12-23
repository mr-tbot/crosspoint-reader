#pragma once

// MOBI (Mobipocket / Kindle MOBI6) parser: PDB container walk, MOBI/EXTH
// headers, and text-record decompression (none / PalmDOC LZ77 / HUFF-CDIC).
//
// Scope: DRM-free MOBI6 (.mobi, .azw, and the MOBI6 half of combo .azw3
// files). Pure-KF8 books (azw3 with no MOBI6 part) and encrypted books are
// rejected with a reason the UI can show. The output is the raw "rawml" HTML
// stream, one text record at a time, plus image-record access; MobiToEpub turns
// that into an EPUB the existing reader opens natively.
//
// Format references: MobileRead wiki (MOBI, PalmDOC, HUFF/CDIC records).

#include <ConvertResult.h>

#include <cstdint>
#include <memory>
#include <string>

class HalFile;

class MobiParser {
 public:
  enum class Error : uint8_t {
    None = 0,
    OpenFailed,
    NotPdb,     // not a BOOKMOBI PDB container
    Encrypted,  // DRM — cannot convert
    Kf8Only,    // pure KF8/azw3, no MOBI6 text
    BadHeader,
    Decompress,
    Oom,
    ReadFailed,  // the card returned an error
    Cancelled,   // the progress callback asked to stop
  };

  explicit MobiParser(std::string path);
  ~MobiParser();

  // Parses the headers and reads the HUFF/CDIC dictionary. Returns false and sets error() on
  // failure. From here on, records are read in pieces with progress reported (at the percent
  // setProgressPercent() last gave) every PROGRESS_IO_BYTES; progress must outlive the parser.
  bool load(const ConvertProgress& progress);
  void setProgressPercent(const int percent) { progressPercent = percent; }

  Error error() const { return err; }
  const char* errorString() const;

  const std::string& title() const { return bookTitle; }
  const std::string& author() const { return bookAuthor; }

  // Most text one record may decompress to: the header's record size is 16-bit.
  static constexpr uint32_t MAX_RECORD_TEXT = 1u << 16;

  // Decompressed size of the full HTML stream (from the PalmDOC header).
  uint32_t rawTextLength() const { return textLength; }
  uint16_t textRecords() const { return textRecordCount; }

  // True when the MOBI header declares UTF-8 text (65001); false = cp1252.
  bool isUtf8() const { return textEncoding == 65001; }

  // Decompresses text record `index` (1 .. textRecords()) into dst, which holds MAX_RECORD_TEXT
  // bytes. `at` is the text offset the record starts at (below rawTextLength()): the text stops
  // at rawTextLength(), so the record yields at most what is left. n may be 0. False on failure,
  // with error() saying why.
  bool readTextRecord(uint16_t index, uint32_t at, uint8_t* dst, uint32_t& n);
  // Stored size of a record: the bytes readTextRecord() reads.
  uint32_t recordBytes(uint16_t index) const;

  // Image records: index is the 1-based "recindex" attribute value used in MOBI HTML.
  // findImage() sets len to the record's size and first to its first byte, or len to 0 when
  // there is no such record or it is not an image (JPEG, PNG, GIF or BMP). False on a read error.
  bool findImage(uint16_t recindex, uint32_t& len, uint8_t& first);
  // Reads n bytes at offset `at` of the image record findImage() found.
  bool readImagePart(uint16_t recindex, uint32_t at, uint8_t* dst, uint32_t n);
  // EXTH 201 cover offset (relative recindex), -1 if none.
  int32_t coverRecindex() const { return coverOffset; }

 private:
  // Counts n bytes read. False when the progress callback asked to stop.
  bool noteRead(uint32_t n);
  // Errors a record read passes on as they are; others mean the record is unusable.
  bool fatal() const { return err == Error::ReadFailed || err == Error::Oom || err == Error::Cancelled; }
  bool readRecordOffsets();
  // Reads at most maxLen bytes of the record into rec (recLen bytes).
  bool readRecord(uint16_t index, uint32_t maxLen = UINT32_MAX);
  bool parseRecord0();
  bool parseHuffCdic();
  // Bytes [at, at + n) of record index: from rec when it holds the whole record, else from the card.
  bool recordPart(uint16_t index, uint32_t at, uint32_t n, uint8_t* out, bool inMemory);
  // The record's text size once its trailing entries (extraDataFlags) are cut off its len bytes.
  bool trimTrailingEntries(uint16_t index, uint32_t len, bool inMemory, uint32_t& payload);
  // The image record recindex names, or 0 when there is none.
  uint32_t imageRecord(uint16_t recindex) const;

  // Decompressors: return bytes written to dst, 0 on error.
  uint32_t decompressPalmDoc(const uint8_t* src, uint32_t srcLen, uint8_t* dst, uint32_t dstCap) const;
  uint32_t decompressHuffCdic(const uint8_t* src, uint32_t srcLen, uint8_t* dst, uint32_t dstCap) const;

  std::string path;
  std::unique_ptr<HalFile> file;
  Error err = Error::None;
  const ConvertProgress* progress = nullptr;  // set by load()
  int progressPercent = 0;
  uint32_t readSinceReport = 0;

  // PDB
  uint16_t numRecords = 0;
  std::unique_ptr<uint32_t[]> recordOffsets;  // numRecords + 1 (file size sentinel)
  // The last record read; kept to be reused, as records are mostly the same size.
  std::unique_ptr<uint8_t[]> rec;
  uint32_t recCap = 0;
  uint32_t recLen = 0;

  // PalmDOC / MOBI header
  uint16_t compression = 0;  // 1 none, 2 PalmDOC, 17480 HUFF/CDIC
  uint32_t textLength = 0;
  uint16_t textRecordCount = 0;
  uint16_t recordSize = 4096;
  uint32_t textEncoding = 65001;
  uint16_t firstImageRecord = 0;  // absolute PDB record index
  uint16_t lastContentRecord = 0;
  uint32_t extraDataFlags = 0;
  uint32_t huffRecord = 0;
  uint32_t huffCount = 0;
  int32_t coverOffset = -1;

  std::string bookTitle;
  std::string bookAuthor;

  // HUFF/CDIC tables (built lazily when compression == 17480)
  struct Cdic {
    std::unique_ptr<uint8_t[]> data;  // the raw CDIC record
    uint32_t size = 0;
  };
  struct HuffCdic {
    uint32_t table1[256];
    uint32_t mincode[33];
    uint32_t maxcode[33];
    std::unique_ptr<Cdic[]> dicts;
    uint32_t dictCount = 0;
    uint32_t codeLength = 0;
    bool ready = false;
  };
  std::unique_ptr<HuffCdic> huff;
};
