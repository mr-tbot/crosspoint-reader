#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

class HalMemory {
 public:
  struct HeapStats {
    size_t freeBytes;
    size_t totalBytes;
    size_t minFreeBytes;
    size_t largestBlockBytes;
  };

  struct PsramDeleter {
    void operator()(uint8_t* buffer) const;
  };
  using PsramBuffer = std::unique_ptr<uint8_t[], PsramDeleter>;
  // Never falls back to internal RAM. Null on allocation failure or absent PSRAM.
  static PsramBuffer allocatePsram(size_t bytes);

  // Default-capability memory includes PSRAM when registered with the allocator.
  static HeapStats getDefaultHeap();
  static HeapStats getInternalHeap();
  static HeapStats getPsramHeap();

  // While alive, ordinary allocations of any size, by every task, try PSRAM before
  // internal RAM (on boards that add PSRAM to malloc; otherwise it does nothing). The
  // destructor restores the build default, so scopes must not nest. For a job that
  // makes many small allocations which would drain internal RAM.
  class PreferPsramScope {
   public:
    PreferPsramScope();
    ~PreferPsramScope();
    PreferPsramScope(const PreferPsramScope&) = delete;
    PreferPsramScope& operator=(const PreferPsramScope&) = delete;
  };
};
