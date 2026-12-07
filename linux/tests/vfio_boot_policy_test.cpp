// SPDX-License-Identifier: GPL-2.0-only
#include "vfio_boot_policy.h"
#include <array>
#include <cstdio>
#include <cstdlib>
using namespace neko::vfio;
namespace {
void check(bool ok, const char *what) {
  if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); }
}
struct Op { uint32_t offset, value; uint8_t kind; };
}
int main() {
  BootGate gate;
  check(!gate.writes() && !gate.can_master(true) && !gate.reset_required(), "default read-only");
  gate.reset_verified();
  check(!gate.writes() && !gate.begin(false), "no mapping, no boot");
  check(gate.begin(true) && gate.reset_required() && !gate.writes(), "reset required before writes");
  check(!gate.begin(true) && !gate.can_master(true), "no repeated begin or early BME");
  gate.reset_verified();
  check(gate.writes() && !gate.can_master(false) && gate.can_master(true), "reset and mapping gate");
  gate.master_verified();
  check(!gate.can_master(true) && gate.reset_required(), "BME armed only once");
  check(register_access(0x4000, 0x1ffc, 4), "ordinary register");
  check(!register_access(0x4000, 0x2804, 4) && register_access(0x4000, 0x2804, 4, true) &&
        register_access(0x4000, 0x280c, 4, true), "boot-only IRQ masks");
  for (auto off : {0x2000u, 0x2100u, 0x2800u, 0x2808u, 0x3000u, 0x4000u, UINT32_MAX})
    check(!register_access(0x4000, off, 4, true), "blocked register range");
  check(!register_access(0x2806, 0x2804, 4, true) && !register_access(0x4000, 0x2804, 1, true), "width and bounds");
  std::array<Op, 2> ops{{{0x20, 0x200, 2}, {0x20, 0x80, 2}}};
  check(ax210_stop_ops(ops), "upstream close contract");
  ops[1].value = 0; check(!ax210_stop_ops(ops), "wrong reset rejected");
  std::puts("VFIO boot policy PASS");
}
