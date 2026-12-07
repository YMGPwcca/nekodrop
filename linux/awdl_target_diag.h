/* SPDX-License-Identifier: MIT */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

struct neko_target_diag {
  uint8_t mac[6];
  unsigned enabled, actions, accepted, rejected, psf, mif, data;
  int peak_rssi, min_rssi;
};
static inline int neko_target_hex(char c) {
  if(c>='0' && c<='9') return c-'0';
  if(c>='a' && c<='f') return c-'a'+10;
  if(c>='A' && c<='F') return c-'A'+10;
  return -1;
}
/* Optional exact address of the operator's own test device. Never changes
 * radio filters, peer validity, or scheduling, and never prints addresses. */
static inline int neko_target_init(struct neko_target_diag *d,const char *s) {
  memset(d,0,sizeof(*d));d->peak_rssi=-128;d->min_rssi=127;
  if(!s) return 1;
  if(strlen(s)!=17) return 0;
  unsigned nonzero=0;
  for(unsigned i=0;i<6;++i) {
    int a=neko_target_hex(s[3*i]),b=neko_target_hex(s[3*i+1]);
    if(a<0 || b<0 || (i<5 && s[3*i+2]!=':')) return 0;
    d->mac[i]=(uint8_t)((a<<4)|b);nonzero|=d->mac[i];
  }
  if(!nonzero || (d->mac[0]&1)) return 0;
  d->enabled=1;return 1;
}
/* Radio link v3 supplies the fixed ten-byte RX radiotap envelope. Return
 * 1 for an observed matching action, 2 for matching IPv6 data, 0 otherwise. */
static inline int neko_target_rx(struct neko_target_diag *d,const uint8_t *p,size_t n) {
  if(!d->enabled || !p || n<50 || n>2314 || p[0] || p[1] || p[2]!=10 || p[3] ||
     p[4]!=0x22 || p[5] || p[6] || p[7] || p[8] || memcmp(p+20,d->mac,6)) return 0;
  int kind=0;
  if(p[10]==0xd0) {
    ++d->actions;
    if(p[40]==0) ++d->psf;
    else if(p[40]==3) ++d->mif;
    kind=1;
  } else if(p[10]==8 || p[10]==0x88) {++d->data;kind=2;}
  if(kind) {
    const int rssi=p[9]<128?(int)p[9]:(int)p[9]-256;
    if(rssi>d->peak_rssi) d->peak_rssi=rssi;
    if(rssi<d->min_rssi) d->min_rssi=rssi;
  }
  return kind;
}
static inline void neko_target_result(struct neko_target_diag *d,int kind,int accepted) {
  if(kind==1) {if(accepted) ++d->accepted;else ++d->rejected;}
}
static inline void neko_target_report(const struct neko_target_diag *d,unsigned elapsed) {
  if(!d->enabled) return;
  printf("P3c3 own-peer observation t=%us: actions=%u PSF=%u MIF=%u accepted=%u rejected=%u data=%u",
      elapsed,d->actions,d->psf,d->mif,d->accepted,d->rejected,d->data);
  if(d->actions || d->data) printf(" RSSI=%d..%d dBm",d->min_rssi,d->peak_rssi);
  else printf(" no matching source address observed");
  putchar('\n');
}
