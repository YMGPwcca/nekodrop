/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Separate unprivileged process, using the pinned upstream OWL library. */
#include "awdl_link_wire.h"
#include "state.h"
#include "tx.h"
#include "rx.h"
#include "log.h"
#include "rx_diagnostics.h"
#include "rssi_policy.h"
#include "data_probe.h"
#include "awdl_discovery_policy.h"
#include "awdl_target_diag.h"
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/random.h>

_Static_assert(RX_OK==0 && RX_IGNORE==1 && RX_IGNORE_FROM_SELF==2 &&
               RX_IGNORE_NOPROMISC==3 && RX_IGNORE_FAILED_CRC==4 &&
               RX_IGNORE_RSSI==5 && RX_IGNORE_PEER==6 &&
               RX_UNEXPECTED_FORMAT==-1 && RX_UNEXPECTED_TYPE==-2 &&
               RX_UNEXPECTED_VALUE==-3 && RX_TOO_SHORT==-3,
               "Diagnostic result labels must match pinned OWL");

static void observe_tlv(struct awdl_peer *peer,uint8_t type,const struct buf *value,
                        struct awdl_state *state,void *arg) {
  (void)peer; (void)state;
  rx_diag_tlv(arg,type,(unsigned)buf_len(value));
}
static void peer_valid(struct awdl_peer *p,void *arg) {
  (void)p;
  ++*(unsigned *)arg;
}
static void init(struct awdl_state *s,struct ieee80211_state *ieee,
                 const struct ether_addr *mac,unsigned *valid) {
  memset(s,0,sizeof(*s)); memset(ieee,0,sizeof(*ieee));
  awdl_init_state(s,"NekoDrop-Linux",mac,CHAN_OPCLASS_6,clock_time_us());
  s->channel.current=CHAN_OPCLASS_6;
  s->peer_cb=peer_valid; s->peer_cb_data=valid;
  ieee80211_init_state(ieee);
}
static int parse(struct awdl_state *s,const uint8_t *p,size_t n,
                 struct rx_diagnostics *d) {
  // Preserve the existing envelope and all upstream parser/RSSI checks.
  if (!rx_diag_begin(d,p,n,AWDL_VERSION_COMPAT)) return RX_UNEXPECTED_FORMAT;
  const struct buf *b=buf_new_const(p,(int)n);
  if (!b) { ++d->no_buffer; return RX_UNEXPECTED_VALUE; }
  struct buf *out[16]; struct buf **end=out;
  int r=awdl_rx(b,&end,s);
  rx_diag_result(d,r);
  for (struct buf **i=out;i<end;++i) buf_free(*i);
  buf_free(b);
  return r;
}
static int selftest(void) {
  struct awdl_state a,b;
  struct ieee80211_state ia,ib;
  struct ether_addr ma={{2,1,2,3,4,5}},mb={{2,6,7,8,9,10}};
  unsigned va=0,vb=0;
  init(&a,&ia,&ma,&va);init(&b,&ib,&mb,&vb);
  struct rx_diagnostics d;rx_diag_init(&d);
  b.tlv_cb=observe_tlv;b.tlv_cb_data=&d;
  uint8_t tx[65535]={0},rx[65535]={0};
  int n=awdl_init_full_action_frame(tx,&a,&ia,AWDL_ACTION_MIF);
  int ok=n>49 && n<2314 && tx[2]==9 && tx[4]==4;
  struct neko_peer_clock generated;
  ok=ok && neko_clock_parse(tx+9,(size_t)n-9,clock_time_us(),&generated) &&
      !memcmp(generated.mac,ma.ether_addr_octet,6);
  if(ok) for(unsigned i=0;i<16;++i) if(generated.channel[i]!=6) ok=0;
  if (ok) {
    rx[2]=10;rx[4]=0x22;rx[9]=(uint8_t)-30;
    memcpy(rx+10,tx+9,(size_t)n-9);
    // Exercise the exact upstream return codes as well as valid discovery.
    rx[9]=(uint8_t)-79;
    ok=b.filter_rssi && b.rssi_threshold==RSSI_THRESHOLD_DEFAULT &&
       parse(&b,rx,(size_t)n+1,&d)==RX_IGNORE_RSSI && vb==0;
    // Reproduce the real AX210 signal range at a lower, explicit threshold.
    ok=ok && neko_rssi_parse("-85",&b.rssi_threshold);
    rx[9]=(uint8_t)-86;
    ok=ok && parse(&b,rx,(size_t)n+1,&d)==RX_IGNORE_RSSI && vb==0;
    rx[9]=(uint8_t)-79;
    const uint8_t version=rx[39];
    rx[39]^=0x80;
    ok=ok && parse(&b,rx,(size_t)n+1,&d)==RX_IGNORE && vb==0;
    rx[39]=version;
    ok=ok && parse(&b,rx,(size_t)n+1,&d)==RX_OK && vb==1;
    // OWL retains its existing grace for a previously discovered peer.
    rx[9]=(uint8_t)-89;
    ok=ok && parse(&b,rx,(size_t)n+1,&d)==RX_OK && vb==1;
    rx[9]=(uint8_t)-91;
    ok=ok && parse(&b,rx,(size_t)n+1,&d)==RX_IGNORE_RSSI && vb==1 &&
       d.result[RX_IGNORE_RSSI+3]==3 && d.result[RX_IGNORE+3]==1 &&
       d.result[RX_OK+3]==2 && d.header_version_mismatch==1;
  }
  awdl_peers_free(a.peers.peers);awdl_peers_free(b.peers.peers);
  if (!ok) { fprintf(stderr,"OWL generated MIF/parser selftest failed\n"); return 1; }
  puts("Pinned OWL MIF generation, configurable RSSI, version checks and peer parser PASS");
  return 0;
}
static int make_mac(struct ether_addr *mac) {
  size_t off=0;
  while (off<6) {
    ssize_t n=getrandom(mac->ether_addr_octet+off,6-off,0);
    if (n<0 && errno==EINTR) continue;
    if (n<=0) return -1;
    off+=(size_t)n;
  }
  mac->ether_addr_octet[0]=(uint8_t)((mac->ether_addr_octet[0]|2)&~1);
  return 0;
}
static int hello(int fd,unsigned ch) {
  const uint64_t end=clock_time_us()+19000000;
  struct neko_link_packet p;
  while (clock_time_us()<end) {
    const int r=neko_link_recv(fd,&p);
    if (r<0) return -1;
    if (r==1) {
      struct radio_link_hello h;
      if (p.header.type!=RADIO_LINK_HELLO || p.header.length!=sizeof(h)) return -1;
      memcpy(&h,p.payload,sizeof(h));
      return h.version==RADIO_LINK_VERSION && h.channel==ch && h.width_mhz==20 &&
             !h.reserved[0] && !h.reserved[1] ? 0 : -1;
    }
    struct pollfd w={fd,POLLIN,0};
    if (poll(&w,1,100)<0 && errno!=EINTR) return -1;
  }
  return -1;
}
int main(int argc,char **argv) {
  log_set_level(LOG_ERR);
  if (argc==2 && !strcmp(argv[1],"--self-test")) return selftest();
  if (argc==2 && !strcmp(argv[1],"--data-self-test")) return data_selftest();
  signed char threshold=RSSI_THRESHOLD_DEFAULT;
  if (argc!=1 && !(argc==3 && !strcmp(argv[1],"--rssi-threshold") &&
                    neko_rssi_parse(argv[2],&threshold))) {
    fprintf(stderr,"Usage: neko_owl_peer_probe [--rssi-threshold -90..-65]\n");return 2;
  }
  const char *env=getenv("NEKO_RADIO_FD"); char *end=NULL;
  errno=0;
  const long num=env?strtol(env,&end,10):-1;
  if (!env || errno || !end || *end || num<3 || num>INT_MAX ||
      geteuid()==0 || !neko_link_valid_fd((int)num)) {
    fprintf(stderr,"Run the unprivileged OWL probe via linux/run-awdl.py\n");return 2;
  }
  const int fd=(int)num;
  const uint8_t ch=(uint8_t)neko_channel(getenv("NEKO_AWDL_CHANNEL"));
  if (!ch || (ch!=6 && !neko_long_discovery()) || hello(fd,ch)<0) {
    fprintf(stderr,"OWL radio HELLO missing or incompatible channel\n");return 1;
  }
  struct neko_target_diag observed;
  if(!neko_target_init(&observed,getenv("NEKO_OBSERVE_PEER_MAC"))) {
    fprintf(stderr,"Invalid own-peer observation MAC\n");return 2;
  }
  struct ether_addr self;
  struct data_probe dp;
  const int tap_mode=data_probe_init(&dp,&self);
  if(tap_mode<0){fprintf(stderr,"Invalid inherited TAP setup\n");return 1;}
  const int extended=neko_long_discovery();
  const struct neko_session_limits limits=neko_limits(extended);
  if(extended && !tap_mode){fprintf(stderr,"Extended discovery requires TAP\n");return 1;}
  const struct ether_addr filter=AWDL_BSSID;
  if ((!tap_mode && make_mac(&self)<0) ||
      neko_link_send(fd,RADIO_LINK_SET_BSSID_FILTER,filter.ether_addr_octet,6)!=1 ||
      neko_link_send(fd,RADIO_LINK_SET_ADDRESS,self.ether_addr_octet,6)!=1 ||
      neko_link_send(fd,RADIO_LINK_SET_CHANNEL,&ch,1)!=1) {
    fprintf(stderr,"OWL radio control handshake failed\n");return 1;
  }
  struct awdl_state s;struct ieee80211_state ieee;
  unsigned valid=0,parsed=0,sent=0,rejected=0;
  init(&s,&ieee,&self,&valid);
  struct awdl_chan selected=CHAN_OPCLASS_6;
  selected.opclass.chan_num=ch;
  selected.opclass.opclass=(uint8_t)neko_opclass(ch);
  s.channel.master=selected;
  s.channel.current=selected;
  awdl_chanseq_init_static(s.channel.sequence,&selected);
  s.rssi_threshold=threshold; // Do not disable the RSSI filter.
  struct rx_diagnostics d;rx_diag_init(&d);
  s.tlv_cb=observe_tlv;s.tlv_cb_data=&d;
  uint64_t start=clock_time_us(),next_psf=start,next_mif=start+55000,next_elect=start+1000000;
  uint64_t last_send=0;
  int failed=0;
  unsigned schedule_samples=0,slot6=0,slot44=0,slot149=0,slot_other=0;
  unsigned mif_aligned=0,mif_bootstrap=0;
  uint64_t next_report=start+10000000;
  unsigned interval_actions=0;
  int interval_rssi=-128;
  printf("OWL connected (unprivileged, channel %u); %us AWDL PSF/MIF exchange; RSSI threshold=%d dBm\n",(unsigned)ch,limits.seconds,(int)threshold);fflush(stdout);
  while (clock_time_us()-start<(uint64_t)limits.seconds*1000000) {
    struct neko_link_packet p;
    for (unsigned i=0;i<64;++i) {
      int r=neko_link_recv(fd,&p);
      if (r==0) break;
      if (r<0 || p.header.type!=RADIO_LINK_RX) {failed=1;break;}
      const int match=neko_target_rx(&observed,p.payload,p.header.length);
      if (tap_mode && p.header.length>=11 &&
          (p.payload[10]==8 || p.payload[10]==0x88)) {
        if(data_rx(&dp,&s,p.payload,p.header.length)<0){failed=1;break;}
      } else {
        const uint64_t received=clock_time_us();
        const int accepted=parse(&s,p.payload,p.header.length,&d)==RX_OK;
        neko_target_result(&observed,match,accepted);
        if (accepted) {
          ++parsed;
          if(extended && p.header.length>=10) {
            neko_clock_record(&dp.clocks,p.payload+10,p.header.length-10,received);
            ++interval_actions;
            const int rssi=(int)(int8_t)p.payload[9];
            if(rssi>interval_rssi) interval_rssi=rssi;
          }
        } else ++rejected;
      }
    }
    if (failed) break;
    uint64_t now=clock_time_us();
    if (now>=next_elect) {
      awdl_peers_remove(s.peers.peers,now>s.peers.timeout?now-s.peers.timeout:0,NULL,NULL);
      awdl_election_run(&s.election,&s.peers);next_elect=now+1000000;
      struct awdl_peer *peer=NULL;
      awdl_peers_it_t it=awdl_peers_it_new(s.peers.peers);
      while(awdl_peers_it_next(it,&peer)==PEERS_OK) {
        if(!peer || !peer->is_valid) continue;
        ++schedule_samples;
        for(unsigned i=0;i<AWDL_CHANSEQ_LENGTH;++i) {
          const uint8_t c=awdl_chan_num(peer->sequence[i],s.channel.enc);
          if(c==6) ++slot6;
          else if(c==44) ++slot44;
          else if(c==149) ++slot149;
          else ++slot_other;
        }
      }
      awdl_peers_it_free(it);
    }
    if((extended || observed.enabled) && now>=next_report) {
      printf("P3c3 RF progress t=%llus: last-10s-actions=%u peak-RSSI=%d valid-table-entries=%u data-TX=%u TAP-RX=%u\n",
             (unsigned long long)((now-start)/1000000),interval_actions,interval_rssi,
             current_valid_peers(&s),dp.tx,dp.rx);
      neko_target_report(&observed,(unsigned)((now-start)/1000000));
      fflush(stdout);
      interval_actions=0;interval_rssi=-128;next_report=now+10000000;
    }
    // In a 32ms guarded window the old 20ms action pacing could
    // preempt queued DNS-SD. Give ready data the first opportunity.
    if(tap_mode && extended && (data_drain_pending(&dp,&s,now)<0 ||
       data_read(&dp,&s,now)<0 || data_send(&dp,&s,&ieee,fd,now,&last_send)<0)) {
      failed=1;break;
    }
    int clock_available=0;
    const int mif_window=extended && peer_window(&dp,&s,now,8,0,0,&clock_available);
    // Align due MIFs when timing is known, but keep bounded bootstrap
    // advertisements to discover new peers and recover from stale timing.
    const int mif=now>=next_mif && (!clock_available || mif_window || now-next_mif>=1050000);
    if (now-last_send>=20000 && (now>=next_psf || mif)) {
      uint8_t frame[65535]={0};
      int n=awdl_init_full_action_frame(frame,&s,&ieee,mif?AWDL_ACTION_MIF:AWDL_ACTION_PSF);
      if (n<=0 || n>2313 || neko_link_send(fd,RADIO_LINK_TX,frame,(size_t)n)!=1) {
        failed=1;break;
      }
      last_send=now;++sent;
      if (mif) {
        next_mif=now+524288;
        if(mif_window) ++mif_aligned;else ++mif_bootstrap;
      } else next_psf=now+(uint64_t)s.psf_interval*1024;
    }
    if(tap_mode && !extended && (data_drain_pending(&dp,&s,now)<0 || data_read(&dp,&s,now)<0 ||
       data_send(&dp,&s,&ieee,fd,now,&last_send)<0)){failed=1;break;}
    struct pollfd w[2]={{fd,POLLIN,0},{dp.fd,POLLIN,0}};
    // A 5ms tick services scheduling and the TAP without busy-looping on a full queue.
    if (poll(w,1,5)<0 && errno!=EINTR) {failed=1;break;}
  }
  printf("OWL action TX=%u parsed RX=%u rejected RX=%u valid-peer events=%u\n",sent,parsed,rejected,valid);
  printf("OWL RSSI filter: threshold=%d dBm grace=%d dB; action version expected=0x%02x\n",
         (int)s.rssi_threshold,(int)s.rssi_grace,(unsigned)AWDL_VERSION_COMPAT);
  rx_diag_print(&d,stdout);
  neko_target_report(&observed,(unsigned)((clock_time_us()-start)/1000000));
  printf("P3c3 observed peer schedule samples=%u slots: ch6=%u ch44=%u ch149=%u other/off=%u\n",
         schedule_samples,slot6,slot44,slot149,slot_other);
  if (valid && parsed) puts("P3c1 OWL peer discovery PASS");
  else puts("P3c1 OWL peer not confirmed (no nearby AWDL peer or incompatible channel/parser)");
  if(tap_mode) {
    printf("P3c2 TAP IPv6: host TX=%u AWDL TX=%u TAP RX=%u invalid/drop=%u expired=%u unknown-peer=%u\n",
           dp.host_tx,dp.tx,dp.rx,dp.invalid,dp.expired,dp.rx_unknown);
    printf("P3c2 peer gate: missing=%u unvalidated=%u peak-valid=%u final-valid=%u host-source-mismatch=%u\n",
           dp.missing,dp.unvalidated,dp.peak_valid,current_valid_peers(&s),dp.wrong_source);
    neko_ip_print("host TX kinds",dp.host_kind);
    printf("P3c3 independent peer clocks: samples=%u unsupported=%u MIF-aligned=%u MIF-bootstrap=%u\n",
           dp.clocks.samples,dp.clocks.rejected,mif_aligned,mif_bootstrap);
    printf("P3c3 multicast TX schedule overlap: with-valid-peer=%u without-known-overlap=%u\n",
           dp.multicast_overlap,dp.multicast_no_overlap);
    neko_ip_print("AWDL TX kinds",dp.tx_kind);
    neko_ip_print("AWDL RX kinds",dp.rx_kind);
    neko_ip_print("immediate peer-gate drop kinds",dp.drop_kind);
    unsigned remaining=0;
    for(unsigned i=0;i<MDNS_PENDING_SLOTS;++i) if(dp.pending.slots[i].len) ++remaining;
    printf("P3c2 deferred mDNS: held=%u initially-missing=%u released=%u expired=%u peer-vanished=%u full=%u remaining=%u\n",
           dp.pending.held,dp.pending.held_unknown,dp.pending.released,dp.pending.expired,dp.pending.missing,dp.pending.full,remaining);
    neko_ip_print("TAP RX kinds",dp.tap_kind);
    if(dp.tx && dp.rx) puts("P3c2 bidirectional IPv6 data reached the TAP");
    else puts("P3c2 IPv6 data exchange not yet confirmed");
    close(dp.fd);
  }
  fflush(stdout);
  awdl_peers_free(s.peers.peers);
  close(fd);
  return failed || !sent || (tap_mode && (!dp.tx || !dp.rx)) ? 1 : 0;
}
