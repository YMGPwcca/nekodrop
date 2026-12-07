/* SPDX-License-Identifier: MIT */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define NEKO_IPV6_MTU 1280u
#define NEKO_ETH_MAX (14u + NEKO_IPV6_MTU)
static inline int neko_unicast(const uint8_t *m) {
  return !(m[0]&1) && (m[0]|m[1]|m[2]|m[3]|m[4]|m[5]);
}
static inline int neko_linklocal(const uint8_t *p) {
  return p[0]==0xfe && (p[1]&0xc0)==0x80;
}
static inline int neko_ipv6_packet(const uint8_t *p,size_t n,const uint8_t *dst) {
  if (!p || n<40 || n>NEKO_IPV6_MTU || (p[0]>>4)!=6 ||
      40u+((unsigned)p[4]<<8)+p[5]!=n || !neko_linklocal(p+8)) return 0;
  if (neko_linklocal(p+24)) return neko_unicast(dst);
  return p[24]==0xff && p[25]==2 && dst[0]==0x33 && dst[1]==0x33 &&
         !memcmp(dst+2,p+36,4);
}
static inline int neko_ether_ipv6(const uint8_t *p,size_t n,const uint8_t *self,int tx) {
  if (!p || n<54 || n>NEKO_ETH_MAX || p[12]!=0x86 || p[13]!=0xdd ||
      !neko_unicast(p+6)) return 0;
  if (tx ? memcmp(p+6,self,6)!=0 : (!(p[0]&1) && memcmp(p,self,6)!=0)) return 0;
  return neko_ipv6_packet(p+14,n-14,p);
}
/* Only non-fragmented, unencrypted, single-MSDU AWDL IPv6 frames.
 * A-MSDU and HT-control frames are deferred, never passed to the old parser. */
static inline int neko_awdl_ipv6(const uint8_t *f,size_t n,const uint8_t *self,int tx) {
  static const uint8_t bssid[]={0,0x25,0,0xff,0x94,0x73};
  static const uint8_t llc[]={0xaa,0xaa,3,0,0x17,0xf2,8,0};
  if (!f || n<80 || n>42+NEKO_IPV6_MTU || (f[0]!=8 && f[0]!=0x88) ||
      (f[1]&0xc7) || (f[22]&15) || !neko_unicast(f+10) ||
      memcmp(f+16,bssid,6)) return 0;
  if (tx ? memcmp(f+10,self,6)!=0 : (!(f[4]&1) && memcmp(f+4,self,6)!=0)) return 0;
  const size_t h=f[0]==0x88?26:24;
  if ((h==26 && ((f[24]&0x80)||(f[25]&1))) || n<h+16+40 ||
      memcmp(f+h,llc,8) || f[h+8]!=3 || f[h+9]!=4 ||
      f[h+12] || f[h+13] || f[h+14]!=0x86 || f[h+15]!=0xdd) return 0;
  return neko_ipv6_packet(f+h+16,n-h-16,f+4);
}
static inline size_t neko_awdl_to_ether(const uint8_t *f,size_t n,const uint8_t *self,
                                       uint8_t *out,size_t cap) {
  if (!neko_awdl_ipv6(f,n,self,0)) return 0;
  const size_t h=f[0]==0x88?26:24, len=n-h-16+14;
  if (!out || cap<len) return 0;
  memcpy(out,f+4,6); memcpy(out+6,f+10,6);
  out[12]=0x86;out[13]=0xdd;
  memcpy(out+14,f+h+16,n-h-16);
  return len;
}
