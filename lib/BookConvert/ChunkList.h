#pragma once

#include <Memory.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

// Append-only list of short records in fixed blocks, read back in order. Growing never copies
// what is stored, so the list never needs twice its size the way a doubling array does, and an
// append fails instead of aborting when memory runs out. For the converters' per-chapter and
// per-entry lists, which a crafted book can make thousands of entries long.
class ChunkList {
  struct Block;

 public:
  static constexpr size_t BLOCK_BYTES = 4080;

  ChunkList() = default;
  ChunkList(const ChunkList&) = delete;
  ChunkList& operator=(const ChunkList&) = delete;
  ~ChunkList() { clear(); }

  void clear() {
    // One block at a time: destroying the chain recursively would take stack per block.
    while (head) head = std::move(head->next);
    tail = nullptr;
    count = 0;
  }

  // Stores n bytes (at most BLOCK_BYTES) in one piece. False when memory ran out.
  bool append(const void* src, const size_t n) {
    if (!tail || BLOCK_BYTES - tail->used < n) {
      auto block = makeUniqueNoThrow<Block>();
      if (!block) return false;
      Block* added = block.get();
      (tail ? tail->next : head) = std::move(block);
      tail = added;
    }
    memcpy(tail->data + tail->used, src, n);
    tail->used += n;
    count++;
    return true;
  }
  size_t size() const { return count; }

  // Walks the records in order; the caller knows each record's length from its content.
  class Reader {
   public:
    explicit Reader(const ChunkList& list) : block(list.head.get()) {}
    // The next record, or nullptr past the last. skip() moves past it.
    const uint8_t* peek() {
      while (block && offset >= block->used) {
        block = block->next.get();
        offset = 0;
      }
      return block ? block->data + offset : nullptr;
    }
    void skip(const size_t n) { offset += n; }

   private:
    const Block* block;
    size_t offset = 0;
  };

 private:
  struct Block {
    std::unique_ptr<Block> next;
    size_t used = 0;
    uint8_t data[BLOCK_BYTES];
  };

  std::unique_ptr<Block> head;
  Block* tail = nullptr;
  size_t count = 0;
};
