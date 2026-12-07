/* SPDX-License-Identifier: MIT */
#pragma once
#include "pending_mdns.h"

/* Neighbor discovery is necessary before link-local unicast TCP. Permit
 * only ordinary local multicast NS/NA in the extra discovery windows.
 * The normal Ethernet/IPv6 gate applies before this scheduling decision. */
static inline int neko_nd_multicast(const uint8_t *f,size_t n,const uint8_t local[16]) {
  static const uint8_t solicited[13]={0xff,2,0,0,0,0,0,0,0,0,0,1,0xff};
  static const uint8_t all_nodes[16]={0xff,2,0,0,0,0,0,0,0,0,0,0,0,0,0,1};
  if(!f || n<78 || n>NEKO_ETH_MAX || f[12]!=0x86 || f[13]!=0xdd || !(f[0]&1)) return 0;
  const uint8_t *p=f+14,*icmp=p+40,*target=icmp+8;
  if((p[0]>>4)!=6 || 40u+((unsigned)p[4]<<8)+p[5]!=n-14 ||
      p[6]!=58 || p[7]!=255 || icmp[1] || memcmp(p+8,local,16) ||
      !neko_linklocal(target) || !neko_ipv6_packet(p,n-14,f)) return 0;
  if(icmp[0]==135) return memcmp(target,local,16)!=0 &&
      !memcmp(p+24,solicited,13) && !memcmp(p+37,target+13,3);
  return icmp[0]==136 && !memcmp(target,local,16) && !(icmp[4]&0x40) &&
      !memcmp(p+24,all_nodes,16);
}
static inline int neko_discovery_multicast(const uint8_t *f,size_t n,const uint8_t local[16]) {
  return mdns_candidate(f,n,local) || neko_nd_multicast(f,n,local);
}
