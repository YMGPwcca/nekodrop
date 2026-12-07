// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>

namespace neko::vfio {
// AX210 BAR0: ordinary registers below 0x2000; only the two device
// interrupt-mask registers above it are needed for the ALIVE probe.
// Never touch the PCI MSI-X vector table (0x2000) or PBA (0x3000).
inline bool register_access(uint64_t bar_size, uint32_t off, size_t width,
                            bool boot = false) {
  if ((width != 1 && width != 4) || off % width ||
      off > bar_size || width > bar_size - off) return false;
  if (off < 0x2000 && width <= 0x2000u - off) return true;
  return boot && width == 4 && (off == 0x2804 || off == 0x280c);
}

class BootGate {
 public:
  bool begin(bool mapped) {
    if (!mapped || attempted_) return false;
    attempted_ = true; return true;
  }
  void reset_verified() { if (attempted_) writes_ = true; }
  bool writes() const { return writes_; }
  bool can_master(bool mapped) const { return writes_ && mapped && !master_; }
  void master_verified() { if (writes_) master_ = true; }
  bool reset_required() const { return attempted_; }
 private:
  bool attempted_ = false, writes_ = false, master_ = false;
};

template<class Ops>
bool ax210_stop_ops(const Ops &ops) {
  // IWX_CSR_RESET / STOP_MASTER / SW_RESET; upstream AX210 close contract.
  return ops.size() == 2 && ops[0].offset == 0x20 &&
         ops[0].kind == 2 && ops[0].value == 0x200 &&
         ops[1].offset == 0x20 && ops[1].kind == 2 && ops[1].value == 0x80;
}
} // namespace neko::vfio
