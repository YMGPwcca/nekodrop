// SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <charconv>
#include <cstdint>
#include <string_view>

namespace neko::txpower {
// Intel REDUCE_TX_POWER_CMD v6, Linux v6.1 fw/api/power.h:
// 16-byte common header + 2*2*11 LE16 chain table + 8-byte tail.
// SET_DEVICE=1, dev_24/dev_52_low/dev_52_high at offsets 10/12/14.
using Command = std::array<uint8_t,112>;
constexpr unsigned max_q8 = 16*8;
constexpr bool valid_q8(unsigned n) { return n>=8 && n<=max_q8; }
constexpr bool device_command(unsigned version,unsigned q8,Command &out) {
  out={};
  if(version!=6 || !valid_q8(q8)) return false;
  out[0]=1;
  for(unsigned off:{10u,12u,14u}) {
    out[off]=static_cast<uint8_t>(q8);
    out[off+1]=static_cast<uint8_t>(q8>>8);
  }
  return true;
}
constexpr bool country(std::string_view s) {
  return s.size()==2 && s!="ZZ" && s[0]>='A' && s[0]<='Z' && s[1]>='A' && s[1]<='Z';
}
struct Plan {
  std::string_view actual, kernel;
  unsigned awdl=0, sta=0, q8=0;
};
inline bool number(std::string_view s,unsigned &n) {
  if(s.empty() || s.size()>3 || (s.size()>1 && s[0]=='0')) return false;
  auto r=std::from_chars(s.data(),s.data()+s.size(),n);
  return r.ec==std::errc{} && r.ptr==s.data()+s.size();
}
inline bool parse(std::string_view s,std::string_view actual,unsigned awdl,unsigned sta,Plan &p) {
  std::array<std::string_view,5> fields{};
  for(unsigned i=0;i<fields.size();++i) {
    const auto sep=s.find(':');
    if(i+1==fields.size()) {if(sep!=s.npos) return false;fields[i]=s;}
    else {if(sep==s.npos) return false;fields[i]=s.substr(0,sep);s.remove_prefix(sep+1);}
  }
  Plan v{fields[0],fields[1]};
  if(!country(v.actual) || !country(v.kernel) || v.actual!=actual ||
     !number(fields[2],v.awdl) || !number(fields[3],v.sta) || !number(fields[4],v.q8) ||
     v.awdl!=awdl || v.sta!=sta || !valid_q8(v.q8)) return false;
  // Narrow first hardware trial: 2.4 GHz AWDL + existing non-DFS 149 STA.
  if(v.actual!=v.kernel && (awdl!=6 || sta!=149)) return false;
  p=v;return true;
}
constexpr bool domain_ok(const Plan &p,std::string_view domain) {
  return country(domain) && (domain==p.actual || domain==p.kernel);
}
} // namespace neko::txpower
