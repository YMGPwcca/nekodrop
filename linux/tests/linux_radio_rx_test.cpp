// SPDX-License-Identifier: GPL-2.0-only
#include "linux_radio_probe.h"
#include <cstdio>
#include <cstdlib>

static void check(bool ok, const char *what) {
  if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); }
}
int main() {
  const auto mac = linux_csr_mac(0x12345678, 0xabcd9abc);
  check(mac == std::array<uint8_t,6>{0x12,0x34,0x56,0x78,0x9a,0xbc}, "CSR MAC low half");
  check(linux_valid_mac(mac) && !linux_valid_mac({}) &&
        !linux_valid_mac({255,255,255,255,255,255}), "MAC validation");
  for (unsigned c : {1u,6u,11u}) {
    check(linux_radio_test_channel(c,9), "active channel rejected");
    for (unsigned f : {0u,1u,8u}) check(!linux_radio_test_channel(c,f), "invalid/passive channel accepted");
  }
  check(!linux_radio_test_channel(44,9) && !linux_radio_test_channel(149,9), "unexpected test band");
  std::array<uint8_t,36> beacon{};
  beacon[0] = 0x80;
  for (size_t i=4; i<10; ++i) beacon[i] = 0xff;
  LinuxRxCounts r;
  r.observe(6,6,nullptr,36);
  r.observe(6,6,beacon.data(),9);
  r.observe(6,1,beacon.data(),beacon.size());
  r.observe(6,6,beacon.data(),24);
  r.observe(6,6,beacon.data(),beacon.size());
  beacon[4] = 0x02;
  r.observe(6,6,beacon.data(),beacon.size());
  check(r.frames==3 && r.beacons==1 && r.off_channel==1, "RX counters");
  std::puts("Linux radio RX policy / MAC decode PASS");
}
