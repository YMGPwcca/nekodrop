// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

// AX210 CSR MAC address: first four bytes in register 0, final two in
// the LOW 16 bits of register 1 (Linux iwl_flip_hw_address).
inline std::array<uint8_t,6> linux_csr_mac(uint32_t a, uint32_t b) {
  return {uint8_t(a >> 24), uint8_t(a >> 16), uint8_t(a >> 8), uint8_t(a),
          uint8_t(b >> 8), uint8_t(b)};
}
inline bool linux_valid_mac(const std::array<uint8_t,6> &mac) {
  if (mac[0] & 1) return false;
  for (auto b : mac) if (b) return true;
  return false;
}
// The firmware's VALID and ACTIVE bits must BOTH be set. Limit this first
// listener test to 2.4 GHz social/non-overlapping channels at 20 MHz.
inline bool linux_radio_test_channel(unsigned channel, uint32_t flags) {
  return (channel == 1 || channel == 6 || channel == 11) && (flags & 9u) == 9u;
}
struct LinuxRxCounts {
  uint64_t frames = 0, beacons = 0, off_channel = 0;
  void observe(unsigned expected, unsigned received, const uint8_t *data, size_t len) {
    if (!data || len < 10) return;
    if (received != expected) { ++off_channel; return; }
    ++frames;
    // Only count broadcast beacon headers. No payload, MAC or SSID retained.
    if (len < 36 || data[0] != 0x80) return;
    for (size_t i = 4; i < 10; ++i) if (data[i] != 0xff) return;
    ++beacons;
  }
};
