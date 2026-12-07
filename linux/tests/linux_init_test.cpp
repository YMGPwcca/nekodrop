// SPDX-License-Identifier: GPL-2.0-only
#include "linux_probe.h"
#include <cstdio>
#include <cstdlib>

static void check(bool ok, const char *what) {
  if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); }
}
int main() {
  check(linux_probe_mode("--probe") == LinuxProbeMode::Prepare, "prepare mode");
  check(linux_probe_mode("--boot") == LinuxProbeMode::Boot, "boot mode");
  check(linux_probe_mode("--init") == LinuxProbeMode::Init, "init mode");
  check(linux_probe_mode("--radio-rx") == LinuxProbeMode::RadioRx, "radio RX mode");
  check(linux_probe_mode("--radio-tx") == LinuxProbeMode::RadioTx, "radio TX mode");
  check(linux_probe_mode("--awdl-link") == LinuxProbeMode::AwdlLink, "AWDL mode");
  check(!linux_probe_mode("--init-extra") && !linux_probe_mode(""), "unknown mode");
  const std::array<uint8_t,6> mac{2,1,2,3,4,5};
  check(!linux_init_error(true,true,8,0,false,3,3,mac), "valid INIT");
  check(linux_init_error(false,true,8,0,false,3,3,mac), "missing INIT_COMPLETE");
  check(linux_init_error(true,false,8,0,false,3,3,mac), "firmware unhealthy");
  check(linux_init_error(true,true,2,0,false,3,3,mac), "missing commands");
  check(linux_init_error(true,true,8,1,false,3,3,mac), "queued command");
  check(linux_init_error(true,true,8,0,true,3,3,mac), "pending command");
  check(linux_init_error(true,true,8,0,false,0,3,mac), "missing TX antennas");
  check(linux_init_error(true,true,8,0,false,3,0,mac), "missing RX antennas");
  check(linux_init_error(true,true,8,0,false,3,3,{}), "zero MAC");
  check(linux_init_error(true,true,8,0,false,3,3,{255,255,255,255,255,255}), "broadcast MAC");
  check(linux_init_error(true,true,8,0,false,3,3,{1,2,3,4,5,6}), "multicast MAC");
  std::puts("Linux INIT probe validation PASS");
}
