/* SPDX-License-Identifier: MIT */
#include "awdl_ipv6.h"
#include <stdio.h>
#include <stdlib.h>
static void check(int ok,const char *why) { if(!ok){fprintf(stderr,"FAIL: %s\n",why);exit(1);} }
int main(void) {
  const uint8_t self[]={2,1,2,3,4,5}, peer[]={2,6,7,8,9,10};
  const uint8_t bssid[]={0,0x25,0,0xff,0x94,0x73};
  const uint8_t llc[]={0xaa,0xaa,3,0,0x17,0xf2,8,0,3,4,0,0,0,0,0x86,0xdd};
  uint8_t f[90]={0}, out[NEKO_ETH_MAX]={0};
  f[0]=8; memcpy(f+4,peer,6);memcpy(f+10,self,6);memcpy(f+16,bssid,6);memcpy(f+24,llc,16);
  f[40]=0x60;f[45]=8;f[46]=58;f[47]=64;f[48]=0xfe;f[49]=0x80;f[64]=0xfe;f[65]=0x80;
  check(neko_awdl_ipv6(f,88,self,1),"TX allowed");
  check(!neko_awdl_ipv6(f,88,self,0) && !neko_awdl_ipv6(f,88,peer,1),"foreign unicast/source rejected");
  check(neko_awdl_to_ether(f,88,peer,out,sizeof(out))==62 && neko_ether_ipv6(out,62,peer,0),"RX Ethernet conversion");
  check(neko_ether_ipv6(out,62,self,1) && !neko_ether_ipv6(out,61,self,1),"TAP size validation");
  check(!neko_awdl_ipv6(f,87,self,1),"IPv6 length mismatch");
  f[1]=0x40;check(!neko_awdl_ipv6(f,88,self,1),"protected frame rejected");f[1]=0;
  f[65]=0;f[64]=0x20;check(!neko_awdl_ipv6(f,88,self,1),"global destination rejected");
  f[64]=0xff;f[65]=2;f[4]=0x33;f[5]=0x33;memcpy(f+6,f+76,4);
  check(neko_awdl_ipv6(f,88,self,1),"link-local multicast accepted");
  f[9]^=1;check(!neko_awdl_ipv6(f,88,self,1),"incorrect multicast MAC rejected");f[9]^=1;
  memmove(f+26,f+24,64);f[0]=0x88;f[24]=0;f[25]=0;
  check(neko_awdl_ipv6(f,90,self,1),"single QoS frame");f[24]=0x80;
  check(!neko_awdl_ipv6(f,90,self,1),"A-MSDU rejected");
  puts("AWDL link-local IPv6 frame policy PASS");return 0;
}
