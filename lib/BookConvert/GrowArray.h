#pragma once

#include <Memory.h>

#include <cstddef>
#include <cstring>
#include <memory>
#include <type_traits>

// Growable array of trivially copyable elements whose growth fails instead of aborting
// (std::vector aborts on OOM without exceptions). For the converters' per-chapter and
// per-entry lists, which a crafted book can make thousands of entries long.
template <typename T>
class GrowArray {
  static_assert(std::is_trivially_copyable_v<T>);

 public:
  // False when memory ran out; the array is unchanged then.
  bool append(const T* src, const size_t k) {
    if (k > cap - len && !grow(len + k)) return false;
    memcpy(d.get() + len, src, k * sizeof(T));
    len += k;
    return true;
  }
  bool push(const T& v) { return append(&v, 1); }

  T& operator[](const size_t i) { return d[i]; }
  const T& operator[](const size_t i) const { return d[i]; }
  const T* data() const { return d.get(); }
  size_t size() const { return len; }

 private:
  bool grow(const size_t want) {
    size_t newCap = cap ? cap : 16;
    while (newCap < want) newCap *= 2;
    auto nd = makeUniqueNoThrow<T[]>(newCap);
    if (!nd) return false;
    if (len) memcpy(nd.get(), d.get(), len * sizeof(T));
    d = std::move(nd);
    cap = newCap;
    return true;
  }

  std::unique_ptr<T[]> d;
  size_t len = 0;
  size_t cap = 0;
};
