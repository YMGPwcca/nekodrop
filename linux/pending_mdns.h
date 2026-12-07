/* SPDX-License-Identifier: MIT */
#pragma once
#include "awdl_ipv6.h"
#include <stdint.h>
#include <string.h>
#define MDNS_PENDING_SLOTS 8
#define MDNS_PENDING_US 2000000u
struct mdns_pending_entry { size_t len; uint64_t deadline; int seen_peer; uint8_t frame[NEKO_ETH_MAX]; };
struct mdns_pending {
  struct mdns_pending_entry slots[MDNS_PENDING_SLOTS];
  unsigned held,released,expired,missing,full,held_unknown;
};
/* This is applied only after the ordinary AWDL/Ethernet IPv6 policy.
 * Hold direct UDP/5353 to the link-local mDNS group or this session only. */
static inline int mdns_candidate(const uint8_t *f,size_t n,const uint8_t local[16]) {
  static const uint8_t group[16]={0xff,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0xfb};
  if (!f || n<74 || n>NEKO_ETH_MAX || f[12]!=0x86 || f[13]!=0xdd) return 0;
  const uint8_t *p=f+14,*u=p+40;
  return p[6]==17 && 40u+((unsigned)p[4]<<8)+p[5]==n-14 &&
         (!memcmp(p+24,group,16) || !memcmp(p+24,local,16)) &&
         u[0]==0x14 && u[1]==0xe9 && u[2]==0x14 && u[3]==0xe9 &&
         ((size_t)u[4]<<8 | u[5])==n-54;
}
static inline int mdns_pending_hold(struct mdns_pending *q,const uint8_t *f,size_t n,
                                    const uint8_t local[16],uint64_t now,int known) {
  if(!mdns_candidate(f,n,local)) return 0;
  for(unsigned i=0;i<MDNS_PENDING_SLOTS;++i) {
    struct mdns_pending_entry *e=&q->slots[i];
    if(e->len && now>=e->deadline) {memset(e,0,sizeof(*e));++q->expired;}
    if(e->len) continue;
    memcpy(e->frame,f,n);e->len=n;e->deadline=now+MDNS_PENDING_US;e->seen_peer=!!known;
    ++q->held;if(!known) ++q->held_unknown;return 1;
  }
  ++q->full;return 0;
}
/* Peer callback: -1 missing, 0 known but incomplete, 1 currently valid.
 * Delivery callback: -1 fatal, 0 backpressure, 1 exact frame delivered. */
static inline int mdns_pending_drain(struct mdns_pending *q,uint64_t now,
    int (*peer)(void *,const uint8_t *),int (*deliver)(void *,const uint8_t *,size_t),void *ctx) {
  for(unsigned i=0;i<MDNS_PENDING_SLOTS;++i) {
    struct mdns_pending_entry *e=&q->slots[i];
    if(!e->len) continue;
    if(now>=e->deadline) {++q->expired;memset(e,0,sizeof(*e));continue;}
    const int state=peer(ctx,e->frame+6);
    if(state<0) {
      if(e->seen_peer) {++q->missing;memset(e,0,sizeof(*e));}
      continue; /* Initially missing: wait for the matching action frame. */
    }
    e->seen_peer=1;
    if(!state) continue;
    const int rc=deliver(ctx,e->frame,e->len);
    if(rc<0) return -1;
    if(rc) {++q->released;memset(e,0,sizeof(*e));}
  }
  return 0;
}
