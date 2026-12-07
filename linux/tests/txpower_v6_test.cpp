// SPDX-License-Identifier: MIT
#include "linux_txpower_v6.h"
#include <cstdlib>
#include <iostream>
using namespace neko::txpower;
static void check(bool v,const char *msg){if(!v){std::cerr<<msg<<'\n';std::exit(1);}}
int main(){
  Command c{};
  check(!device_command(5,128,c)&&!device_command(7,128,c),"only v6 ABI");
  check(!device_command(6,0,c)&&!device_command(6,129,c),"cap range");
  check(device_command(6,128,c)&&c.size()==112,"device cap payload");
  for(unsigned i=0;i<c.size();++i) check(c[i]==(i==0?1:i==10||i==12||i==14?128:0),"exact v6 wire bytes");
  Plan p;
  check(parse("VN:US:6:149:128","VN",6,149,p),"observed overlapping domain");
  check(domain_ok(p,"US")&&domain_ok(p,"VN")&&!domain_ok(p,"00")&&!domain_ok(p,"DE"),"domain must remain in checked pair");
  check(!parse("US:US:6:149:128","VN",6,149,p),"global country mismatch");
  check(!parse("VN:US:6:44:128","VN",6,44,p),"mismatch limited to 6+149");
  check(!parse("VN:US:6:149:129","VN",6,149,p),"power too high");
  check(!parse("VN:US:6:149:0","VN",6,149,p),"zero invalid");
  check(!parse("VN:US:6:149:128:1","VN",6,149,p),"extra field");
  check(!parse("VN:US:06:149:128","VN",6,149,p),"noncanonical channel");
  check(!parse("VN:US:6:149:128","VN",6,44,p),"stale AP channel");
  check(!parse("VN:00:6:149:128","VN",6,149,p),"unknown firmware domain");
  check(parse("VN:VN:6:149:80","VN",6,149,p)&&!domain_ok(p,"US"),"same-domain remains strict");
  std::cout<<"Intel v6 device power and bounded channel/domain policy PASS\n";
}
