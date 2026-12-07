// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

enum class LinuxProbeMode { Prepare, Boot, Init, RadioRx, RadioTx, AwdlLink };

inline std::optional<LinuxProbeMode> linux_probe_mode(std::string_view arg) {
  if (arg == "--probe") return LinuxProbeMode::Prepare;
  if (arg == "--boot") return LinuxProbeMode::Boot;
  if (arg == "--init") return LinuxProbeMode::Init;
  if (arg == "--radio-rx") return LinuxProbeMode::RadioRx;
  if (arg == "--radio-tx") return LinuxProbeMode::RadioTx;
  if (arg == "--awdl-link") return LinuxProbeMode::AwdlLink;
  return std::nullopt;
}

inline const char *linux_init_error(bool init_done, bool healthy,
                                    unsigned commands, unsigned queued, bool pending,
                                    unsigned tx_ant, unsigned rx_ant,
                                    const std::array<uint8_t,6> &mac) {
  if (!init_done || !healthy) return "firmware INIT or health check failed";
  if (commands < 3 || queued || pending) return "command ring did not complete cleanly";
  if (!tx_ant || !rx_ant) return "NVM antenna masks are invalid";
  bool nonzero = false;
  for (auto b : mac) nonzero |= b != 0;
  if (!nonzero || (mac[0] & 1)) return "NVM MAC address is invalid";
  return nullptr;
}
