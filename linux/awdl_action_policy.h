// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace neko::awdl_link {
using Mac = std::array<uint8_t,6>;
inline constexpr Mac bssid{0x00,0x25,0x00,0xff,0x94,0x73};
inline constexpr Mac broadcast{255,255,255,255,255,255};
inline constexpr uint8_t channel=6;
inline constexpr size_t max_action=2304;
inline bool local_mac(std::span<const uint8_t> m) {
  return m.size()==6 && (m[0]&3)==2;
}
inline bool action(std::span<const uint8_t> f) {
  constexpr std::array<uint8_t,5> apple{0x7f,0,0x17,0xf2,8};
  if (f.size()<40 || f.size()>max_action || f[0]!=0xd0 ||
      (f[1]&0xc7) || (f[22]&15) || (f[10]&1) ||
      !std::equal(bssid.begin(),bssid.end(),f.begin()+16) ||
      !std::equal(apple.begin(),apple.end(),f.begin()+24) ||
      (f[30]!=0 && f[30]!=3)) return false;
  // AWDL action fixed header is 16 bytes; check all trailing TLV bounds.
  for (size_t off=40; off<f.size();) {
    if (f.size()-off<3) return false;
    const size_t len=f[off+1] | (size_t(f[off+2])<<8);
    off+=3;
    if (len>f.size()-off) return false;
    off+=len;
  }
  return true;
}
inline std::span<const uint8_t> tx_action(std::span<const uint8_t> p,const Mac &self) {
  // Pinned OWL sends a nine-byte, rate-only radiotap header and no FCS.
  if (p.size()<9 || p[0] || p[1] || p[2]!=9 || p[3] || p[4]!=4 || p[5] || p[6] || p[7]) return {};
  const auto f=p.subspan(9);
  if (!action(f) || !std::equal(self.begin(),self.end(),f.begin()+10) ||
      !std::equal(broadcast.begin(),broadcast.end(),f.begin()+4)) return {};
  return f;
}
inline bool allowed_channel(uint32_t flags) { return (flags&9u)==9u; }
} // namespace neko::awdl_link
