#pragma once

#include <ConvertResult.h>
#include <HalStorage.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "PdfObject.h"

// Growable byte buffer with nothrow allocation. std::vector aborts on OOM
// under -fno-exceptions; this returns false instead, which matters for the
// multi-megabyte decoded-stream buffers this library moves around.
class ByteBuf {
 public:
  // Growth to LARGE bytes or more needs a free PSRAM block KEEP_FREE bytes larger, which
  // leaves room for the bounded std::string/std::vector work around it (those abort on OOM).
  static constexpr size_t LARGE = 64 * 1024;
  static constexpr size_t KEEP_FREE = 1024 * 1024;
  // Allocations refused so far. A conversion that saw one fails with NoMemory, so what it
  // produces never depends on how much memory happened to be free.
  static inline uint32_t failedAllocations = 0;

  ByteBuf() = default;
  // The defaulted moves would move the pointer but copy len/cap, leaving the
  // moved-from buffer claiming a non-zero size over null data -- size() lies and
  // data() is nullptr. Reset the source's bookkeeping explicitly.
  ByteBuf(ByteBuf&& o) noexcept : d(std::move(o.d)), len(o.len), cap(o.cap) {
    o.len = 0;
    o.cap = 0;
  }
  ByteBuf& operator=(ByteBuf&& o) noexcept {
    if (this != &o) {
      d = std::move(o.d);
      len = o.len;
      cap = o.cap;
      o.len = 0;
      o.cap = 0;
    }
    return *this;
  }
  ByteBuf(const ByteBuf&) = delete;
  ByteBuf& operator=(const ByteBuf&) = delete;

  uint8_t* data() { return d.get(); }
  const uint8_t* data() const { return d.get(); }
  size_t size() const { return len; }
  bool empty() const { return len == 0; }
  void clear() { len = 0; }
  size_t capacity() const { return cap; }

  bool reserve(size_t want);    // grow capacity to >= want; false on OOM
  bool setSize(size_t newLen);  // reserve + set length (bytes uninitialized on grow)
  bool append(const uint8_t* src, size_t k);
  void advance(size_t k) { len += k; }  // after an external write into reserved space
  void truncate(size_t newLen) {
    if (newLen < len) len = newLen;
  }
  // Hands the storage over; the buffer is empty afterwards.
  std::unique_ptr<uint8_t[]> release() {
    len = 0;
    cap = 0;
    return std::move(d);
  }

 private:
  std::unique_ptr<uint8_t[]> d;
  size_t len = 0;
  size_t cap = 0;
};

// PDF document reader: xref chains (classic tables and 1.5+ xref streams with
// PNG/TIFF predictors), object and object-stream loading, stream filters
// (FlateDecode, ASCIIHexDecode, RunLengthDecode), and the page-tree walk.
// Read-only; no RTTI, no exceptions; every loop bounded. Public entry point
// for conversions is PdfToEpub.
class PdfDoc {
 public:
  struct Page {
    uint32_t objNum = 0;
    uint32_t resourceOwner = 0;  // the page or ancestor node whose /Resources apply; 0 = none
  };

  // Decoded size of one stream (page contents, forms, object and xref streams). Real ones
  // are far smaller; decoding one can briefly hold the raw bytes and 2.5 times this.
  static constexpr size_t MAX_DECODED = 2u * 1024 * 1024;

  // Opens + indexes the document. Encrypted documents return Drm. progress is reported
  // (at progressPercent) every few reads for as long as the document is open.
  ConvertResult open(const std::string& path, const ConvertProgress& progress);
  // Reports progress now: the caller's chance to cancel, yield and feed the watchdog.
  void tick();
  void setProgressPercent(int percent) { progressPercent = percent; }
  // Ok, or why the conversion must not be kept: cancelled, a read error, or memory that
  // ran out. Reading and decoding stop working once it is not Ok.
  ConvertResult failure() const;
  void noteOutOfMemory() { outOfMemory = true; }

  // Load object N. False = unusable object (caller degrades gracefully).
  bool loadObject(uint32_t num, PdfObj& out, int depth = 0);
  // Follow Ref indirection (loads into storage); other kinds pass through
  // unchanged. Returns nullptr when the chain is broken.
  const PdfObj* resolve(const PdfObj* o, PdfObj& storage, int depth = 0);
  // Decode a Stream object's data through its /Filter chain. False when the
  // stream is corrupt, decodes to more than maxOut bytes, or uses an unsupported
  // filter (DCT/JPX/LZW/...). sizeHint: the expected decoded size, reserved up front.
  // With cut, a stream that decodes to more than maxOut keeps its first maxOut bytes
  // instead (content streams: the text before the cut is still worth having).
  bool getStreamData(const PdfObj& stream, ByteBuf& out, size_t maxOut, size_t sizeHint = 0, bool cut = false);
  // Raw (still encoded) stream bytes. Used for /DCTDecode image passthrough,
  // where the encoded JPEG *is* the wanted output.
  bool getRawStream(const PdfObj& stream, ByteBuf& out, size_t maxOut);

  const std::vector<Page>& pages() const { return pageList; }
  const PdfObj& info() const { return infoDict; }
  uint32_t fileSize() const { return fsize; }

 private:
  static constexpr uint32_t MAX_OBJECTS = 262144;
  static constexpr int MAX_XREF_SECTIONS = 32;
  static constexpr size_t MAX_PAGES = 5000;
  // Page-tree nodes visited, pages included: a balanced tree of MAX_PAGES pages needs far
  // fewer, and each costs at least one object read.
  static constexpr size_t MAX_PAGE_TREE_NODES = 20000;
  static constexpr size_t MAX_OBJ_WINDOW = 2u * 1024 * 1024;
  // First read window for one object: most objects are a few hundred bytes, and the
  // window grows when the object runs past it.
  static constexpr size_t FIRST_OBJ_WINDOW = 2048;
  // Decoded object streams kept for reuse, together. Real ones are tens of KB.
  static constexpr size_t OBJSTM_CACHE_BYTES = 2u * 1024 * 1024;
  // Object-stream bytes decoded per document, cache misses included: the larger of these
  // two. Objects whose stream would go past it are unusable. A real file decodes each of its
  // object streams about once; a crafted one can make two large streams evict each other on
  // every object it asks for.
  static constexpr size_t OBJSTM_DECODE_MIN = 64u * 1024 * 1024;
  static constexpr size_t OBJSTM_DECODE_PER_FILE_BYTE = 32;
  // Decoded bytes between progress reports while inflating: decoding needs no reads.
  static constexpr size_t INFLATE_BYTES_PER_TICK = 1024 * 1024;
  // Reads between progress reports. Each is at most a few KB except the large stream reads.
  static constexpr uint32_t READS_PER_TICK = 64;

  struct XrefEntry {
    uint32_t val = 0;     // type 1: file offset; type 2: objstm object number
    uint16_t aux = 0;     // type 1: generation;  type 2: index within objstm
    uint8_t type = 0xFF;  // 0 free, 1 offset, 2 in-objstm, 0xFF unset
  };

  struct ObjStmSlot {
    uint32_t stmNum = 0;
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t age = 0;
    ByteBuf data;
  };

  size_t readUpTo(uint32_t ofs, void* buf, size_t len);  // clamped read, returns bytes read
  bool findStartXref(uint32_t& ofs);
  bool parseXrefChain(uint32_t startOfs);
  bool parseXrefAt(uint32_t ofs, uint32_t& prevOut);
  bool parseClassicXref(uint32_t ofs, uint32_t& prevOut, uint32_t& xrefStmOut);
  bool parseXrefEntries(uint32_t& absInOut, uint32_t start, uint32_t count);
  bool parseXrefStream(uint32_t ofs, uint32_t& prevOut);
  void parseTrailerDict(const PdfObj& dict, uint32_t& prevOut, uint32_t& xrefStmOut);
  bool parseDictAt(uint32_t ofs, PdfObj& out);
  void storeXref(uint32_t num, uint8_t type, uint32_t val, uint16_t aux);
  bool loadObjectAt(uint32_t ofs, uint32_t expectNum, PdfObj& out, int depth);
  bool loadFromObjStm(uint32_t stmNum, uint32_t wantNum, PdfObj& out, int depth);
  bool applyFilter(const std::string& name, const PdfObj* parms, ByteBuf& in, ByteBuf& out, size_t maxOut, bool cut);
  bool applyPredictor(const PdfObj* parms, ByteBuf& buf);
  bool inflateAll(const uint8_t* src, size_t len, ByteBuf& out, size_t maxOut, bool cut);
  bool readHexStream(const PdfObj& stream, ByteBuf& out, size_t maxOut, size_t sizeHint);
  bool collectPages(uint32_t nodeNum, uint32_t inheritedResOwner, int depth);

  HalFile file;
  uint32_t fsize = 0;
  uint32_t headerOfs = 0;             // offset of %PDF- when junk precedes the header
  std::unique_ptr<XrefEntry[]> xref;  // nothrow: up to MAX_OBJECTS entries (2 MB)
  uint32_t xrefCount = 0;
  uint32_t rootNum = 0;
  uint32_t infoNum = 0;
  bool encrypted = false;
  PdfObj infoDict;
  std::vector<Page> pageList;
  std::unique_ptr<uint8_t[]> visitedNodes;  // page-tree cycle guard: one bit per object
  size_t visitedCount = 0;
  ObjStmSlot objStmCache[4];  // ponytail: tiny LRU; grow if ObjStm-heavy PDFs thrash
  uint32_t objStmClock = 0;
  size_t objStmDecodeLeft = 0;
  uint32_t failedObjStm[8] = {};  // object streams that did not decode, not tried again
  uint32_t failedObjStmNext = 0;
  size_t inflated = 0;  // bytes inflated so far, failed streams included
  size_t inflatedAtTick = 0;
  ByteBuf window;  // reused object-parse window

  const ConvertProgress* progress = nullptr;
  int progressPercent = 0;
  uint32_t readsSinceTick = 0;
  uint32_t failedAllocationsAtOpen = 0;
  bool cancelled = false;
  bool readError = false;
  bool outOfMemory = false;
};
