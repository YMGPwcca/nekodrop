/* SPDX-License-Identifier: MIT */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define NEKO_CLOCK_MAX 32
#define NEKO_CLOCK_TTL_US 2000000u
#define NEKO_EAW_US 65536u
struct neko_peer_clock {
  uint64_t received;
  uint16_t aw, countdown;
  uint8_t mac[6], channel[16], used;
};
struct neko_clock_table {
  struct neko_peer_clock clocks[NEKO_CLOCK_MAX];
  unsigned samples, rejected;
};
static inline unsigned neko_le16(const uint8_t *p) {
  return p[0] | ((unsigned)p[1]<<8);
}
/* Called only after the pinned OWL parser accepts a complete action frame.
 * Decode the peer's own phase and channel sequence, not a shared local clock.
 * Support the 16-TU AW / presence=4 format used by pinned OWL. */
static inline int neko_clock_parse(const uint8_t *f,size_t n,uint64_t now,
                                   struct neko_peer_clock *out) {
  if (!f || !out || n<40 || f[0]!=0xd0 || (f[10]&1)) return 0;
  struct neko_peer_clock c;
  memset(&c,0,sizeof(c));
  int have_sync=0,have_seq=0;
  for(size_t pos=40;pos<n;) {
    if(n-pos<3) return 0;
    unsigned type=f[pos],len=neko_le16(f+pos+1);pos+=3;
    if(len>n-pos) return 0;
    const uint8_t *p=f+pos;
    if(type==4) {
      if(have_sync || len<33 || neko_le16(p+5)!=16 || p[27]!=4) return 0;
      c.countdown=(uint16_t)neko_le16(p+1);c.aw=(uint16_t)neko_le16(p+29);
      if(!c.countdown || c.countdown>64) return 0;
      have_sync=1;
    } else if(type==18) {
      if(have_seq || len<6 || p[0]!=15 || p[2] || p[3]!=3 || neko_le16(p+4)!=65535) return 0;
      unsigned width=p[1]==0?1:(p[1]==1 || p[1]==3)?2:0;
      if(!width || len<6+16*width) return 0;
      for(unsigned i=0;i<16;++i) c.channel[i]=p[6+i*width+(p[1]==1?1:0)];
      have_seq=1;
    }
    pos+=len;
  }
  if(!have_sync || !have_seq) return 0;
  memcpy(c.mac,f+10,6);c.received=now;c.used=1;*out=c;return 1;
}
static inline void neko_clock_record(struct neko_clock_table *t,const uint8_t *f,size_t n,uint64_t now) {
  struct neko_peer_clock c;
  if(!neko_clock_parse(f,n,now,&c)) {++t->rejected;return;}
  unsigned slot=0;
  for(unsigned i=0;i<NEKO_CLOCK_MAX;++i) {
    if(t->clocks[i].used && !memcmp(t->clocks[i].mac,c.mac,6)) {slot=i;break;}
    if(!t->clocks[i].used || (t->clocks[slot].used && t->clocks[i].received<t->clocks[slot].received)) slot=i;
  }
  t->clocks[slot]=c;++t->samples;
}
static inline const struct neko_peer_clock *neko_clock_find(const struct neko_clock_table *t,const uint8_t *mac,uint64_t now) {
  for(unsigned i=0;i<NEKO_CLOCK_MAX;++i) {
    const struct neko_peer_clock *c=&t->clocks[i];
    if(c->used && now>=c->received && now-c->received<NEKO_CLOCK_TTL_US && !memcmp(c->mac,mac,6)) return c;
  }
  return NULL;
}
/* Phase follows OWL sync_update_last: floor the AW counter to an EAW,
 * then advance by elapsed time and the received countdown. Counter wrap
 * at 65536 AWs is harmless because 16384 EAWs is divisible by 16. */
static inline int neko_clock_window(const struct neko_peer_clock *c,uint64_t now,
                                    unsigned ch,unsigned guard_tu,int common_only) {
  if(!c || !c->used || now<c->received || now-c->received>=NEKO_CLOCK_TTL_US ||
      !c->countdown || c->countdown>64 || !ch || guard_tu>=32) return 0;
  uint64_t elapsed=(64u-c->countdown)*1024u+now-c->received;
  unsigned slot=(unsigned)((c->aw/4u+elapsed/NEKO_EAW_US)%16u);
  unsigned phase=(unsigned)(elapsed%NEKO_EAW_US),guard=guard_tu*1024u;
  return c->channel[slot]==ch && (!common_only || slot==0 || slot==10) &&
         phase>=guard && phase<NEKO_EAW_US-guard;
}
