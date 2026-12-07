// SPDX-License-Identifier: GPL-2.0-only
#include "proxy.h"
#include "dma.h"
#include "vfio_transport.h"
#include "iova_arena.h"

using neko::vfio::Session;
using neko::vfio::IovaArena;

RegProxy::~RegProxy() { close_linux(); }
bool RegProxy::open(std::string &error) {
  error = "Linux requires explicit open_bdf; automatic hardware selection disabled";
  return false;
}
bool RegProxy::open_bdf(const std::string &bdf, std::string &error) {
  if (_linux_session) { error = "proxy already open"; return false; }
  try {
    auto s = std::make_shared<Session>();
    s->open(bdf);
    _vendor = 0x8086; _device = 0x2725;
    _subsystem = static_cast<uint16_t>(s->subsystem_id() >> 16);
    _subsystem_vendor = static_cast<uint16_t>(s->subsystem_id());
    _bar_len = s->bar_len(); _failed = false;
    _linux_session = std::move(s); _handle = _linux_session.get();
    return true;
  } catch (const std::exception &e) { error = e.what(); return false; }
}
bool RegProxy::close_linux() noexcept {
  _handle = nullptr;
  if (!_linux_session) return true;
  const bool ok = _linux_session->release();
  _linux_session.reset();
  return ok;
}
bool RegProxy::begin_linux_boot(std::string &error) {
  if (!_linux_session || _failed) { error = "VFIO session unavailable"; return false; }
  try { _linux_session->begin_boot(); return true; }
  catch (const std::exception &e) { error = e.what(); _failed = true; return false; }
}
bool RegProxy::batch(std::vector<RegOp> &ops) {
  if (!_linux_session || _failed || ops.empty()) return false;
  const bool active = _linux_session->boot_writes();
  for (const auto &op : ops) {
    if (op.kind > 3 || (op.kind != 0 && !active) ||
        !neko::vfio::register_access(_bar_len, op.offset, 4, active)) {
      std::cerr << "VFIO rejected register operation at 0x" << std::hex << op.offset << std::dec << '\n';
      _failed = true; return false;
    }
  }
  try {
    for (auto &op : ops) {
      if (op.kind == 0) op.value = _linux_session->read32(op.offset);
      else {
        uint32_t value = op.value;
        if (op.kind == 2) value = _linux_session->read32(op.offset) | op.value;
        if (op.kind == 3) value = _linux_session->read32(op.offset) & ~op.value;
        _linux_session->write_register(op.offset, value, 4);
      }
    }
    return true;
  } catch (const std::exception &e) {
    std::cerr << "VFIO register batch failed: " << e.what() << '\n';
    _failed = true; return false;
  }
}
uint32_t RegProxy::read32(uint32_t off) {
  std::vector<RegOp> ops{{off, 0, 0}};
  return batch(ops) ? ops[0].value : UINT32_MAX;
}
void RegProxy::write32(uint32_t off, uint32_t value) {
  if (!is_open()) { _failed = true; return; }
  std::vector<RegOp> ops{{off, value, 1}}; batch(ops);
}
void RegProxy::write8(uint32_t off, uint8_t value) {
  if (!_linux_session || _failed) { _failed = true; return; }
  try { _linux_session->write_register(off, value, 1); }
  catch (const std::exception &e) {
    std::cerr << "VFIO byte write failed: " << e.what() << '\n'; _failed = true;
  }
}
void RegProxy::set_bits(uint32_t off, uint32_t bits) {
  if (!is_open()) { _failed = true; return; }
  std::vector<RegOp> ops{{off, bits, 2}}; batch(ops);
}
void RegProxy::clear_bits(uint32_t off, uint32_t bits) {
  if (!is_open()) { _failed = true; return; }
  std::vector<RegOp> ops{{off, bits, 3}}; batch(ops);
}
bool RegProxy::set_close_ops(const std::vector<RegOp> &ops) {
  if (!_linux_session || _failed) return false;
  // Never disarm the VFIO reset requirement when upstream stop clears this.
  if (ops.empty()) return true;
  if (!neko::vfio::ax210_stop_ops(ops)) return false;
  // VFIO owns the stop-on-close lifecycle, not a userspace replay on crash.
  try { _linux_session->arm_bus_master(); return true; }
  catch (const std::exception &e) {
    std::cerr << "VFIO DMA arming failed: " << e.what() << '\n'; _failed = true; return false;
  }
}

DmaPool::~DmaPool() = default; // Session owns the mapping, never the pool.
bool DmaPool::attach(RegProxy &proxy, std::string &error) {
  if (_linux_session || !proxy.is_open() || proxy.failed() || !proxy._linux_session) {
    error = "DMA pool requires a fresh attachment to an open VFIO proxy"; return false;
  }
  _linux_session = proxy._linux_session; return true;
}
bool DmaPool::ready() const { return _arena && _linux_session && _linux_session->dma_ready(); }
bool DmaPool::init(size_t pages, size_t min_pages, std::string &error) {
  pages = std::min(pages, IovaArena::max_pages);
  if (_arena || !_linux_session || !_linux_session->active() || !pages || !min_pages || pages < min_pages) {
    error = "DMA arena is unavailable or exceeds the 64 MiB experimental cap"; return false;
  }
  try {
    auto a = std::make_shared<IovaArena>();
    auto *va = _linux_session->map_dma(pages * kPageBytes);
    if (!a->init(va, Session::iova(), pages)) { error = "invalid IOVA arena"; return false; }
    _arena = std::move(a); return true;
  } catch (const std::exception &e) { error = e.what(); return false; }
}
DmaBuf DmaPool::alloc(size_t size, size_t align) {
  if (!ready()) return {};
  auto b = _arena->alloc(size, align);
  return {b.va, b.pa, b.size};
}
DmaBuf DmaPool::alloc_page() { return alloc(kPageBytes, kPageBytes); }
void DmaPool::trim() { if (ready()) _arena->trim(); }
bool DmaPool::grow(size_t, std::string &error) { error = "fixed contiguous IOVA arena; growing unsupported"; return false; }
bool DmaPool::fits(std::vector<size_t> runs) const { return ready() && _arena->fits(runs); }
bool DmaPool::reserve_runs(std::vector<size_t> runs) { return ready() && _arena->reserve_runs(runs); }
size_t DmaPool::pages_locked() const { return ready() ? _arena->pages() : 0; }
size_t DmaPool::pages_used() const { return ready() ? _arena->used() : 0; }
size_t DmaPool::longest_run() const { return ready() ? _arena->longest_run() : 0; }
size_t DmaPool::runs_of(size_t n) const { return ready() ? _arena->runs_of(n) : 0; }
uint64_t DmaPool::available_bytes() {
  const long p = sysconf(_SC_AVPHYS_PAGES), s = sysconf(_SC_PAGESIZE);
  return p > 0 && s > 0 && uint64_t(p) <= UINT64_MAX / uint64_t(s) ? uint64_t(p) * uint64_t(s) : 0;
}
