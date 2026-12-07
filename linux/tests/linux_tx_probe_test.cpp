// SPDX-License-Identifier: GPL-2.0-only
#include "linux_tx_probe.h"
#include <cstdio>
#include <cstdlib>
using namespace linux_tx_probe;
static void check(bool ok, const char *why) {
  if (!ok) { std::fprintf(stderr,"FAIL: %s\n",why); std::exit(1); }
}
int main() {
  const Mac self{2,1,2,3,4,5}, ap{2,8,9,10,11,12};
  const auto req=request(self,0xabc);
  check(req.size()==24+2+ssid.size()+16 && req[0]==0x40, "probe request layout");
  check(mac_at(req.data()+4,broadcast) && mac_at(req.data()+10,self) && mac_at(req.data()+16,broadcast), "probe addresses");
  check(req[22]==0xc0 && req[23]==0xab && req[24]==0 && req[25]==ssid.size(), "sequence and SSID IE");
  check(request({},1).empty() && request(ap,4096).empty() && request({4,1,2,3,4,5},1).empty(), "reject unsafe sender/sequence");
  std::vector<uint8_t> frame(36,0);
  frame[0]=0x80; frame[34]=1;
  std::copy(broadcast.begin(),broadcast.end(),frame.begin()+4);
  std::copy(ap.begin(),ap.end(),frame.begin()+10);
  std::copy(ap.begin(),ap.end(),frame.begin()+16);
  frame.push_back(0); frame.push_back(static_cast<uint8_t>(ssid.size()));
  for (char c:ssid) frame.push_back(static_cast<uint8_t>(c));
  check(match_ap(frame.data(),frame.size(),false,self)==ap, "matching beacon");
  check(!match_ap(frame.data(),frame.size()-1,false,self), "truncated SSID");
  frame.back()='X'; check(!match_ap(frame.data(),frame.size(),false,self), "wrong SSID"); frame.back()='t';
  frame[34]=0; check(!match_ap(frame.data(),frame.size(),false,self), "not an infrastructure AP"); frame[34]=1;
  frame[0]=0x50; std::copy(self.begin(),self.end(),frame.begin()+4);
  check(match_ap(frame.data(),frame.size(),true,self)==ap, "directed probe response");
  check(!match_ap(frame.data(),frame.size(),true,ap), "wrong receiver");
  frame[10]^=1; check(!match_ap(frame.data(),frame.size(),true,self), "wrong transmitter");
  for (unsigned c:channels) check(allowed_channel(c,9) && !allowed_channel(c,1), "regulatory flag gate");
  check(!allowed_channel(14,9) && !allowed_channel(36,9) && !allowed_channel(6,8), "band or VALID gate");
  check(passed(1,1,1,0,0,1,true), "end-to-end success");
  check(!passed(1,1,1,0,0,0,true) && !passed(1,0,0,0,1,1,true) && !passed(1,1,0,1,0,1,true) && !passed(4,4,4,0,0,1,true), "fail closed on missing RF evidence or bad TX");
  std::puts("Linux bounded TX probe fixture PASS");
}
