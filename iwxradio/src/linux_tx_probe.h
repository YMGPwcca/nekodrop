// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "linux_radio_probe.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace linux_tx_probe {
using Mac = std::array<uint8_t,6>;
inline constexpr std::string_view ssid = "NekoDrop-Test";
inline constexpr Mac broadcast{255,255,255,255,255,255};
inline constexpr std::array<uint8_t,13> channels{6,1,11,2,3,4,5,7,8,9,10,12,13};
inline bool allowed_channel(unsigned ch, uint32_t flags) {
  return ch >= 1 && ch <= 13 && (flags & 9u) == 9u;
}
inline bool mac_at(const uint8_t *data, const Mac &mac) {
  return std::equal(mac.begin(), mac.end(), data);
}
// Accept only an infrastructure beacon or probe response for the test SSID.
// The caller already verified the RX channel and hardware CRC status.
inline std::optional<Mac> match_ap(const uint8_t *data, size_t len,
                                   bool response, const Mac &receiver) {
  if (!data || len < 36 || data[0] != (response ? 0x50 : 0x80) ||
      (data[1] & 0x43) || !(data[34] & 1) ||
      !mac_at(data+4, response ? receiver : broadcast)) return std::nullopt;
  Mac bssid{};
  std::copy_n(data+16,6,bssid.begin());
  if (!linux_valid_mac(bssid) || !mac_at(data+10,bssid)) return std::nullopt;
  // SSID is a bounded information element, not a C string.
  for (size_t at=36; at+2<=len;) {
    const auto id=data[at++], n=data[at++];
    if (n>len-at) return std::nullopt;
    if (id==0) {
      if (n==ssid.size() && std::equal(ssid.begin(),ssid.end(),data+at)) return bssid;
      return std::nullopt;
    }
    at+=n;
  }
  return std::nullopt;
}
inline std::vector<uint8_t> request(const Mac &sender, unsigned seq) {
  if (!linux_valid_mac(sender) || !(sender[0] & 2) || seq>4095) return {};
  std::vector<uint8_t> frame(24,0);
  frame[0]=0x40; // ordinary Probe Request, no association or authentication
  std::copy(broadcast.begin(),broadcast.end(),frame.begin()+4);
  std::copy(sender.begin(),sender.end(),frame.begin()+10);
  std::copy(broadcast.begin(),broadcast.end(),frame.begin()+16);
  frame[22]=static_cast<uint8_t>(seq<<4);
  frame[23]=static_cast<uint8_t>(seq>>4);
  frame.push_back(0); frame.push_back(static_cast<uint8_t>(ssid.size()));
  for (char c:ssid) frame.push_back(static_cast<uint8_t>(c));
  constexpr uint8_t rates[]{1,8,0x82,0x84,0x8b,0x96,0x0c,0x12,0x18,0x24,50,4,0x30,0x48,0x60,0x6c};
  for (auto b:rates) frame.push_back(b);
  return frame;
}
inline bool passed(unsigned submitted, unsigned completed, unsigned success,
                   unsigned failed, unsigned queued, unsigned responses, bool healthy) {
  return healthy && submitted>0 && submitted<=3 && completed==submitted &&
         success==submitted && failed==0 && queued==0 && responses>0;
}
} // namespace linux_tx_probe
