/* SPDX-License-Identifier: MIT */
#include "ipv6_probe_diag.h"
#include <stdlib.h>
static void check(int ok,const char *s) {if(!ok){fprintf(stderr,"FAIL: %s\n",s);exit(1);}}
int main(void) {
  const uint8_t mac[]={2,0xbb,0xaa,0xfb,0xbd,0xd0};
  const uint8_t want[]={0xfe,0x80,0,0,0,0,0,0,0,0xbb,0xaa,0xff,0xfe,0xfb,0xbd,0xd0};
  uint8_t ip[16];neko_eui64(mac,ip);check(!memcmp(ip,want,16),"EUI64");
  uint8_t p[64]={0};p[0]=0x60;p[5]=8;p[6]=58;p[40]=128;
  check(neko_ip_kind_of(p,48)==NEKO_ECHO_REQ,"echo request");
  p[40]=129;check(neko_ip_kind_of(p,48)==NEKO_ECHO_REPLY,"echo reply");
  p[40]=135;check(neko_ip_kind_of(p,48)==NEKO_NS,"NS");
  p[40]=136;check(neko_ip_kind_of(p,48)==NEKO_NA,"NA");
  p[6]=0;p[5]=16;p[40]=58;p[41]=0;p[48]=143;
  check(neko_ip_kind_of(p,56)==NEKO_MLD,"MLD with hop by hop");
  p[41]=255;check(neko_ip_kind_of(p,56)==NEKO_OTHER,"truncated extension");
  p[6]=44;check(neko_ip_kind_of(p,56)==NEKO_OTHER,"fragment ignored");
  p[6]=17;p[5]=8;p[40]=0x14;p[41]=0xe9;
  check(neko_ip_kind_of(p,48)==NEKO_MDNS,"mDNS");
  check(neko_ip_kind_of(p,47)==NEKO_OTHER && neko_ip_kind_of(NULL,48)==NEKO_OTHER,"bounds");
  puts("IPv6 metadata diagnostic fixture PASS");return 0;
}
