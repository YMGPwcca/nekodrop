/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "awdl_ipv6.h"
#include "awdl_session.h"
#include "awdl_peer_clock.h"
#include "ipv6_probe_diag.h"
#include "pending_mdns.h"
#include "awdl_rendezvous.h"
#include "awdl_link_wire.h"
#include "state.h"
#include "tx.h"
#include "schedule.h"
#include <fcntl.h>
#include <limits.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>

#define DATA_QUEUE 16
struct data_entry { size_t len; uint64_t expires; uint8_t frame[NEKO_ETH_MAX]; };
struct data_probe {
  int fd;
  struct data_entry q[DATA_QUEUE];
  struct mdns_pending pending;
  struct neko_clock_table clocks;
  int timed;
  unsigned host_tx,tx,rx,invalid,expired,rx_unknown,tx_limit;
  unsigned missing,unvalidated,wrong_source,peak_valid;
  unsigned multicast_overlap,multicast_no_overlap;
  uint8_t local_ip[16];
  unsigned host_kind[NEKO_IP_KINDS],tx_kind[NEKO_IP_KINDS],
           rx_kind[NEKO_IP_KINDS],tap_kind[NEKO_IP_KINDS],drop_kind[NEKO_IP_KINDS];
};
static inline int hex_digit(char c) {
  return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;
}
/* 0 = normal action-only mode; 1 = validated TAP; -1 = invalid setup. */
static inline int data_probe_init(struct data_probe *d,struct ether_addr *self) {
  memset(d,0,sizeof(*d)); d->fd=-1;
  d->timed=neko_long_discovery();
  d->tx_limit=neko_limits(d->timed).data_limit;
  const char *fd=getenv("NEKO_TAP_FD"),*mac=getenv("NEKO_TAP_MAC");
  if (!fd && !mac) return 0;
  if (!fd || !mac || strlen(mac)!=12) return -1;
  char *end=NULL; errno=0;
  long n=strtol(fd,&end,10);
  if (errno || !end || *end || n<3 || n>INT_MAX) return -1;
  struct ifreq req; memset(&req,0,sizeof(req));
  if (ioctl((int)n,TUNGETIFF,&req)<0 || strncmp(req.ifr_name,"awdl0",IFNAMSIZ) ||
      (req.ifr_flags&(IFF_TUN|IFF_TAP|IFF_NO_PI))!=(IFF_TAP|IFF_NO_PI)) return -1;
  const int flags=fcntl((int)n,F_GETFL);
  if (flags<0 || !(flags&O_NONBLOCK)) return -1;
  for (unsigned i=0;i<6;++i) {
    int hi=hex_digit(mac[2*i]),lo=hex_digit(mac[2*i+1]);
    if (hi<0 || lo<0) return -1;
    self->ether_addr_octet[i]=(uint8_t)((hi<<4)|lo);
  }
  if ((self->ether_addr_octet[0]&3)!=2) return -1;
  neko_eui64(self->ether_addr_octet,d->local_ip);
  d->fd=(int)n; return 1;
}
static inline int data_deliver(struct data_probe *d,const uint8_t *eth,size_t len) {
  ssize_t written;
  do { written=write(d->fd,eth,len); } while(written<0 && errno==EINTR);
  if (written<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) return 0;
  if (written!=(ssize_t)len) return -1;
  neko_ip_count(d->tap_kind,eth,len);
  ++d->rx; return 1;
}
struct pending_context { struct data_probe *d; struct awdl_state *s; uint64_t now; };
static inline int data_peer_state(void *arg,const uint8_t *mac) {
  struct pending_context *ctx=arg;
  struct ether_addr src;memcpy(src.ether_addr_octet,mac,6);
  struct awdl_peer *peer=NULL;
  if(awdl_peer_get(ctx->s->peers.peers,&src,&peer)!=PEERS_OK || !peer ||
     (ctx->now>=peer->last_update && ctx->now-peer->last_update>=ctx->s->peers.timeout)) return -1;
  return peer->is_valid ? 1 : 0;
}
static inline int data_pending_deliver(void *arg,const uint8_t *eth,size_t len) {
  return data_deliver(((struct pending_context *)arg)->d,eth,len);
}
static inline int data_drain_pending(struct data_probe *d,struct awdl_state *s,uint64_t now) {
  struct pending_context ctx={d,s,now};
  return mdns_pending_drain(&d->pending,now,data_peer_state,data_pending_deliver,&ctx);
}
static inline int data_rx(struct data_probe *d,struct awdl_state *s,const uint8_t *p,size_t n) {
  uint8_t eth[NEKO_ETH_MAX];
  if (d->fd<0 || n<10 || p[0] || p[1] || p[2]!=10 || p[3] ||
      p[4]!=0x22 || p[5] || p[6] || p[7] || p[8]) return -1;
  const size_t len=neko_awdl_to_ether(p+10,n-10,s->self_address.ether_addr_octet,eth,sizeof(eth));
  if (!len) { ++d->invalid; return 0; }
  neko_ip_count(d->rx_kind,eth,len);
  struct pending_context ctx={d,s,clock_time_us()};
  const int status=data_peer_state(&ctx,eth+6);
  if (status<=0) {
    if (status<0) ++d->missing;
    else ++d->unvalidated;
    // Extended discovery may see mDNS before the matching action frame.
    // Never deliver it until the same source becomes a fresh, valid peer.
    if ((status==0 || d->timed) &&
        mdns_pending_hold(&d->pending,eth,len,d->local_ip,ctx.now,status==0)) return 0;
    neko_ip_count(d->drop_kind,eth,len);
    ++d->rx_unknown; return 0;
  }
  const int written=data_deliver(d,eth,len);
  if(written<0) return -1;
  if(!written) ++d->invalid;
  return 0;
}
static inline int data_read(struct data_probe *d,struct awdl_state *s,uint64_t now) {
  for (unsigned i=0;i<DATA_QUEUE;++i) {
    struct data_entry *e=&d->q[i];
    if (e->len && now>=e->expires) { e->len=0;++d->expired; }
    if (e->len) continue;
    uint8_t frame[2048];
    ssize_t n;
    do { n=read(d->fd,frame,sizeof(frame)); } while (n<0 && errno==EINTR);
    if (n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) break;
    if (n<=0) return -1;
    if (!neko_ether_ipv6(frame,(size_t)n,s->self_address.ether_addr_octet,1)) {
      ++d->invalid; continue;
    }
    if (memcmp(frame+22,d->local_ip,16)) {++d->wrong_source; continue;}
    neko_ip_count(d->host_kind,frame,(size_t)n);
    memcpy(e->frame,frame,(size_t)n);e->len=(size_t)n;
    e->expires=now+4000000;++d->host_tx;
  }
  return 0;
}
static inline unsigned current_valid_peers(struct awdl_state *s) {
  unsigned count=0;
  struct awdl_peer *peer=NULL;
  awdl_peers_it_t it=awdl_peers_it_new(s->peers.peers);
  while(awdl_peers_it_next(it,&peer)==PEERS_OK) if(peer && peer->is_valid) ++count;
  awdl_peers_it_free(it);
  return count;
}
static inline int peer_seen_recently(const struct awdl_state *s,const struct awdl_peer *peer,uint64_t now) {
  return peer && now>=peer->last_update && now-peer->last_update<s->peers.timeout;
}
static inline int peer_fresh(const struct awdl_state *s,const struct awdl_peer *peer,uint64_t now) {
  return peer_seen_recently(s,peer,now) && peer->is_valid;
}
/* Independent peer phase, keyed by the actual transmitter. The old OWL
 * offset field is never populated in the pinned RX implementation. */
static inline int peer_window(struct data_probe *d,struct awdl_state *s,uint64_t now,
                              unsigned guard,int common_only,int require_valid,int *available) {
  int found=0;
  const unsigned ch=awdl_chan_num(s->channel.current,s->channel.enc);
  struct awdl_peer *peer=NULL;
  awdl_peers_it_t it=awdl_peers_it_new(s->peers.peers);
  if(available) *available=0;
  while(awdl_peers_it_next(it,&peer)==PEERS_OK) {
    // Accepted PSF timing is enough to schedule a discovery MIF, but
    // never enough to authorize ordinary data TX or delivery.
    if(!peer_seen_recently(s,peer,now) || (require_valid && !peer->is_valid)) continue;
    const struct neko_peer_clock *c=neko_clock_find(&d->clocks,peer->addr.ether_addr_octet,now);
    if(!c) continue;
    if(available) *available=1;
    if(neko_clock_window(c,now,ch,guard,common_only)) {found=1;break;}
  }
  awdl_peers_it_free(it);return found;
}
static inline int legacy_peer_overlap(struct awdl_state *s,uint64_t now) {
  int found=0;
  struct awdl_peer *peer=NULL;
  awdl_peers_it_t it=awdl_peers_it_new(s->peers.peers);
  while(awdl_peers_it_next(it,&peer)==PEERS_OK) {
    if(peer && peer->is_valid && awdl_same_channel_as_peer(s,now,peer)) {found=1;break;}
  }
  awdl_peers_it_free(it);return found;
}
/* OWL scheduling is reused, but this initial probe has one fixed channel,
 * bounded queues, small MTU and no aggregate data RX. */
static inline int data_send(struct data_probe *d,struct awdl_state *s,
                            struct ieee80211_state *ieee,int radio,uint64_t now,
                            uint64_t *last) {
  if (d->tx>=d->tx_limit || now-*last<20000) return 0;
  const unsigned valid=current_valid_peers(s);
  if (valid>d->peak_valid) d->peak_valid=valid;
  if (!valid) return 0;
  for(unsigned i=0;i<DATA_QUEUE;++i) {
    struct data_entry *e=&d->q[i];if (!e->len) continue;
    if (now>=e->expires) {e->len=0;++d->expired;continue;}
    struct ether_addr dst;memcpy(dst.ether_addr_octet,e->frame,6);
    if (e->frame[0]&1) {
      if(d->timed) {
        // DNS-SD and necessary local neighbor discovery use the same
        // bounded peer rendezvous windows. Other multicast retains 0/10.
        const int discovery=neko_discovery_multicast(e->frame,e->len,d->local_ip);
        if(!peer_window(d,s,now,AWDL_MULTICAST_GUARD_TU,!discovery,1,NULL)) continue;
      } else if (!awdl_is_multicast_eaw(s,now) || awdl_can_send_in(s,now,AWDL_MULTICAST_GUARD_TU)!=0) continue;
    } else {
      struct awdl_peer *peer=NULL;
      if (awdl_peer_get(s->peers.peers,&dst,&peer)!=PEERS_OK || !peer_fresh(s,peer,now)) continue;
      if(d->timed) {
        const unsigned ch=awdl_chan_num(s->channel.current,s->channel.enc);
        const struct neko_peer_clock *c=neko_clock_find(&d->clocks,dst.ether_addr_octet,now);
        if(!neko_clock_window(c,now,ch,8,0)) continue;
      } else if(awdl_can_send_unicast_in(s,peer,now,AWDL_UNICAST_GUARD_TU)!=0) continue;
    }
    uint8_t frame[65535]={0};
    const int n=awdl_init_full_data_frame(frame,&s->self_address,&dst,e->frame+14,
                                          (unsigned)(e->len-14),s,ieee);
    if (n<9 || n>(int)sizeof(frame) ||
        !neko_awdl_ipv6(frame+9,(size_t)n-9,s->self_address.ether_addr_octet,1)) return -1;
    const int sent=neko_link_send(radio,RADIO_LINK_TX,frame,(size_t)n);
    if (sent<0) return -1;
    if (!sent) return 0; /* retain queued Ethernet frame on socket backpressure */
    if (e->frame[0]&1) {
      if(d->timed || legacy_peer_overlap(s,now)) ++d->multicast_overlap;
      else ++d->multicast_no_overlap;
    }
    neko_ip_count(d->tx_kind,e->frame,e->len);
    e->len=0;++d->tx;*last=now;return 0;
  }
  return 0;
}
static inline int data_selftest(void) {
  struct awdl_state s;struct ieee80211_state ieee;
  const struct ether_addr src={{2,1,2,3,4,5}},dst={{2,6,7,8,9,10}};
  memset(&s,0,sizeof(s));memset(&ieee,0,sizeof(ieee));
  awdl_init_state(&s,"NekoDrop-Linux",&src,CHAN_OPCLASS_6,clock_time_us());
  ieee80211_init_state(&ieee);
  uint8_t eth[62]={0},f[65535]={0},out[NEKO_ETH_MAX]={0};
  memcpy(eth,dst.ether_addr_octet,6);memcpy(eth+6,src.ether_addr_octet,6);
  eth[12]=0x86;eth[13]=0xdd;eth[14]=0x60;eth[19]=8;eth[20]=58;eth[21]=64;
  eth[22]=0xfe;eth[23]=0x80;eth[38]=0xfe;eth[39]=0x80;
  const int n=awdl_init_full_data_frame(f,&src,&dst,eth+14,sizeof(eth)-14,&s,&ieee);
  int ok=n==97 && neko_awdl_ipv6(f+9,(size_t)n-9,src.ether_addr_octet,1) &&
      neko_awdl_to_ether(f+9,(size_t)n-9,dst.ether_addr_octet,out,sizeof(out))==sizeof(eth) &&
      !memcmp(out,eth,sizeof(eth));
  awdl_peers_free(s.peers.peers);
  if(!ok){fprintf(stderr,"OWL generated IPv6/Ethernet round-trip failed\n");return 1;}
  puts("Pinned OWL data generator and bounded IPv6 Ethernet decode PASS");return 0;
}
