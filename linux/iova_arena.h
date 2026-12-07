// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <vector>

namespace neko::vfio {
// Only device-visible IOVAs are contiguous; backing host pages need not be.
// The VFIO session owns the mapping. No individual allocation is unmapped.
struct Slice {
  uint8_t *va = nullptr;
  uint64_t pa = 0; // device IOVA, not host physical address
  size_t size = 0;
  explicit operator bool() const { return va != nullptr; }
};
class IovaArena {
 public:
  static constexpr size_t page = 4096;
  static constexpr size_t max_pages = 16384; // 64 MiB
  bool init(uint8_t *va, uint64_t iova, size_t pages) {
    if (base_ || !va || reinterpret_cast<uintptr_t>(va) % page ||
        !iova || iova % page || !pages || pages > max_pages ||
        iova > UINT64_MAX - pages * page) return false;
    base_ = va; iova_ = iova; pages_ = pages; return true;
  }
  size_t pages() const { return pages_; }
  size_t used() const { return used_; }
  size_t longest_run() const { return sealed_ ? 0 : pages_ - cursor_; }
  size_t runs_of(size_t n) const { return n ? longest_run() / n : 0; }
  bool fits(const std::vector<size_t> &need) const {
    size_t left = longest_run();
    for (size_t n : need) { if (!n || n > left) return false; left -= n; }
    return base_ && !sealed_;
  }
  bool reserve_runs(const std::vector<size_t> &need) {
    if (reserved_once_ || cursor_ || used_ || !fits(need)) return false;
    reserved_once_ = true;
    // Multi-page reservations are carved first, as in upstream DmaRuns.
    for (size_t n : need) if (n > 1) { reserved_.emplace(n, cursor_); cursor_ += n; }
    return true;
  }
  Slice alloc_page() { return alloc(page, page); }
  Slice alloc(size_t bytes, size_t align = 256) {
    if (!base_ || sealed_ || !bytes || bytes > pages_ * page || !align ||
        align > page || (align & (align - 1))) return {};
    if (bytes < page) {
      size_t off = (part_used_ + align - 1) & ~(align - 1);
      if (!part_ || off + bytes > page) {
        if (cursor_ == pages_) return {};
        part_ = cursor_++; ++used_; part_used_ = 0; off = 0;
      }
      part_used_ = off + bytes;
      return slice(*part_ * page + off, bytes);
    }
    const size_t n = (bytes + page - 1) / page;
    size_t first;
    const auto it = reserved_.find(n);
    if (it != reserved_.end()) { first = it->second; reserved_.erase(it); }
    else { if (n > longest_run()) return {}; first = cursor_; cursor_ += n; }
    used_ += n;
    return slice(first * page, bytes);
  }
  // Linux keeps the whole IOMMU mapping until the device has been closed.
  void trim() { sealed_ = true; reserved_.clear(); part_.reset(); }
 private:
  Slice slice(size_t offset, size_t bytes) const {
    auto *va = base_ + offset;
    std::memset(va, 0, bytes);
    return {va, iova_ + offset, bytes};
  }
  uint8_t *base_ = nullptr;
  uint64_t iova_ = 0;
  size_t pages_ = 0, cursor_ = 0, used_ = 0, part_used_ = 0;
  std::optional<size_t> part_;
  std::multimap<size_t, size_t> reserved_;
  bool sealed_ = false, reserved_once_ = false;
};
} // namespace neko::vfio
