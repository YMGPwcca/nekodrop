/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

enum neko_ip_kind {
  NEKO_ECHO_REQ, NEKO_ECHO_REPLY, NEKO_NS, NEKO_NA, NEKO_MLD,
  NEKO_ICMP_OTHER, NEKO_MDNS, NEKO_UDP, NEKO_TCP, NEKO_OTHER, NEKO_IP_KINDS
};
static inline void neko_eui64(const uint8_t mac[6],uint8_t ip[16]) {
  memset(ip,0,16); ip[0]=0xfe;ip[1]=0x80;
  ip[8]=mac[0]^2;ip[9]=mac[1];ip[10]=mac[2];ip[11]=0xff;
  ip[12]=0xfe;ip[13]=mac[3];ip[14]=mac[4];ip[15]=mac[5];
}
/* Metadata only. Walk bounded common IPv6 extension headers, but do not
 * interpret fragmented or encrypted payloads. */
static inline enum neko_ip_kind neko_ip_kind_of(const uint8_t *p,size_t n) {
  if (!p || n<40 || (p[0]>>4)!=6 || 40u+((unsigned)p[4]<<8)+p[5]!=n) return NEKO_OTHER;
  unsigned next=p[6];size_t off=40;
  for(unsigned i=0;i<8 && (next==0 || next==43 || next==60);++i) {
    if(n-off<2) return NEKO_OTHER;
    size_t len=((size_t)p[off+1]+1)*8;
    if(len>n-off) return NEKO_OTHER;
    next=p[off];off+=len;
  }
  if(next==58 && n-off>=4) {
    switch(p[off]) {
      case 128:return NEKO_ECHO_REQ;
      case 129:return NEKO_ECHO_REPLY;
      case 135:return NEKO_NS;
      case 136:return NEKO_NA;
      case 130:case 131:case 132:case 143:return NEKO_MLD;
      default:return NEKO_ICMP_OTHER;
    }
  }
  if(next==17 && n-off>=8) {
    const unsigned src=((unsigned)p[off]<<8)|p[off+1], dst=((unsigned)p[off+2]<<8)|p[off+3];
    return src==5353 || dst==5353 ? NEKO_MDNS : NEKO_UDP;
  }
  return next==6 && n-off>=20 ? NEKO_TCP : NEKO_OTHER;
}
static inline void neko_ip_count(unsigned counts[NEKO_IP_KINDS],const uint8_t *eth,size_t len) {
  if(len>=14) ++counts[neko_ip_kind_of(eth+14,len-14)];
}
static inline void neko_ip_print(const char *label,const unsigned counts[NEKO_IP_KINDS]) {
  static const char *const names[]={"echo-request","echo-reply","NS","NA","MLD","other-ICMPv6","mDNS","UDP","TCP","other"};
  printf("P3c2 %s:",label);
  for(unsigned i=0;i<NEKO_IP_KINDS;++i) if(counts[i]) printf(" %s=%u",names[i],counts[i]);
  putchar('\n');
}
