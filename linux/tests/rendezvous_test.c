/* SPDX-License-Identifier: MIT */
#include "awdl_rendezvous.h"
#include <stdio.h>
#include <stdlib.h>
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"FAIL: %s\n",why);exit(1);}}
int main(void){
  const uint8_t local[16]={0xfe,0x80,0,0,0,0,0,0,0,0,0,0xff,0xfe,1,2,3};
  const uint8_t peer[16]={0xfe,0x80,0,0,0,0,0,0,0,0,0,0xff,0xfe,4,5,6};
  uint8_t f[86]={0},*p=f+14,*i=p+40;
  f[0]=0x33;f[1]=0x33;f[2]=0xff;memcpy(f+3,peer+13,3);f[6]=2;f[12]=0x86;f[13]=0xdd;
  p[0]=0x60;p[5]=32;p[6]=58;p[7]=255;memcpy(p+8,local,16);
  p[24]=0xff;p[25]=2;p[35]=1;p[36]=0xff;memcpy(p+37,peer+13,3);
  i[0]=135;memcpy(i+8,peer,16);i[24]=1;i[25]=1;
  check(neko_discovery_multicast(f,sizeof(f),local),"NS uses discovery window");
  p[7]=64;check(!neko_nd_multicast(f,sizeof(f),local),"hop limit");p[7]=255;
  p[39]^=1;check(!neko_nd_multicast(f,sizeof(f),local),"wrong solicited node");p[39]^=1;
  i[1]=1;check(!neko_nd_multicast(f,sizeof(f),local),"ICMP code");i[1]=0;
  i[0]=128;check(!neko_discovery_multicast(f,sizeof(f),local),"echo still common slots");i[0]=143;
  check(!neko_discovery_multicast(f,sizeof(f),local),"MLD still common slots");
  i[0]=136;memcpy(i+8,local,16);memset(p+24,0,16);p[24]=0xff;p[25]=2;p[39]=1;
  memset(f+2,0,4);f[5]=1;
  check(neko_nd_multicast(f,sizeof(f),local),"own multicast NA");
  i[4]=0x40;check(!neko_nd_multicast(f,sizeof(f),local),"no solicited multicast NA");i[4]=0;
  memcpy(i+8,peer,16);check(!neko_nd_multicast(f,sizeof(f),local),"not another host's NA");
  for(size_t n=0;n<sizeof(f);++n) check(!neko_nd_multicast(f,n,local),"truncated");
  puts("AWDL discovery rendezvous policy PASS");return 0;
}
