/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Separate unprivileged process, using the pinned upstream OWL library. */
#include "awdl_link_wire.h"
#include "state.h"
#include "tx.h"
#include "rx.h"
#include "log.h"
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/random.h>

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
static int parse(struct awdl_state *s,const uint8_t *p,size_t n) {
  // The radio server emits exactly this radiotap header and action frames.
  if (n<50 || n>2314 || p[0] || p[1] || p[2]!=10 || p[3] ||
      p[4]!=0x22 || p[5] || p[6] || p[7] || p[8] || p[10]!=0xd0) return -1;
  const struct buf *b=buf_new_const(p,(int)n);
  if (!b) return -1;
  struct buf *out[16]; struct buf **end=out;
  int r=awdl_rx(b,&end,s);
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
  uint8_t tx[65535]={0},rx[65535]={0};
  int n=awdl_init_full_action_frame(tx,&a,&ia,AWDL_ACTION_MIF);
  int ok=n>49 && n<2314 && tx[2]==9 && tx[4]==4;
  if (ok) {
    rx[2]=10;rx[4]=0x22;rx[9]=(uint8_t)-30;
    memcpy(rx+10,tx+9,(size_t)n-9);
    ok=parse(&b,rx,(size_t)n+1)==RX_OK && vb==1;
  }
  awdl_peers_free(a.peers.peers);awdl_peers_free(b.peers.peers);
  if (!ok) { fprintf(stderr,"OWL generated MIF/parser selftest failed\n"); return 1; }
  puts("Pinned OWL MIF generation and peer parser PASS");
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
static int hello(int fd) {
  const uint64_t end=clock_time_us()+15000000;
  struct neko_link_packet p;
  while (clock_time_us()<end) {
    const int r=neko_link_recv(fd,&p);
    if (r<0) return -1;
    if (r==1) {
      struct radio_link_hello h;
      if (p.header.type!=RADIO_LINK_HELLO || p.header.length!=sizeof(h)) return -1;
      memcpy(&h,p.payload,sizeof(h));
      return h.version==RADIO_LINK_VERSION && h.channel==6 && h.width_mhz==20 &&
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
  const char *env=getenv("NEKO_RADIO_FD"); char *end=NULL;
  errno=0;
  const long num=env?strtol(env,&end,10):-1;
  if (argc!=1 || !env || errno || !end || *end || num<3 || num>INT_MAX ||
      geteuid()==0 || !neko_link_valid_fd((int)num)) {
    fprintf(stderr,"Run the unprivileged OWL probe via linux/run-awdl.py\n");return 2;
  }
  const int fd=(int)num;
  if (hello(fd)<0) {fprintf(stderr,"OWL radio HELLO missing or incompatible\n");return 1;}
  struct ether_addr self;
  const struct ether_addr filter=AWDL_BSSID;
  const uint8_t ch=6;
  if (make_mac(&self)<0 ||
      neko_link_send(fd,RADIO_LINK_SET_BSSID_FILTER,filter.ether_addr_octet,6)!=1 ||
      neko_link_send(fd,RADIO_LINK_SET_ADDRESS,self.ether_addr_octet,6)!=1 ||
      neko_link_send(fd,RADIO_LINK_SET_CHANNEL,&ch,1)!=1) {
    fprintf(stderr,"OWL radio control handshake failed\n");return 1;
  }
  struct awdl_state s;struct ieee80211_state ieee;
  unsigned valid=0,parsed=0,sent=0,rejected=0;
  init(&s,&ieee,&self,&valid);
  uint64_t start=clock_time_us(),next_psf=start,next_mif=start+55000,next_elect=start+1000000;
  uint64_t last_send=0;
  int failed=0;
  printf("OWL connected (unprivileged, channel 6); 20s AWDL PSF/MIF exchange\n");fflush(stdout);
  while (clock_time_us()-start<20000000) {
    struct neko_link_packet p;
    for (unsigned i=0;i<64;++i) {
      int r=neko_link_recv(fd,&p);
      if (r==0) break;
      if (r<0 || p.header.type!=RADIO_LINK_RX) {failed=1;break;}
      if (parse(&s,p.payload,p.header.length)==RX_OK) ++parsed;
      else ++rejected;
    }
    if (failed) break;
    uint64_t now=clock_time_us();
    if (now>=next_elect) {
      awdl_peers_remove(s.peers.peers,now>s.peers.timeout?now-s.peers.timeout:0,NULL,NULL);
      awdl_election_run(&s.election,&s.peers);next_elect=now+1000000;
    }
    if (now-last_send>=20000 && (now>=next_psf || now>=next_mif)) {
      const int mif=now>=next_mif;
      uint8_t frame[65535]={0};
      int n=awdl_init_full_action_frame(frame,&s,&ieee,mif?AWDL_ACTION_MIF:AWDL_ACTION_PSF);
      if (n<=0 || n>2313 || neko_link_send(fd,RADIO_LINK_TX,frame,(size_t)n)!=1) {
        failed=1;break;
      }
      last_send=now;++sent;
      if (mif) next_mif=now+524288;
      else next_psf=now+(uint64_t)s.psf_interval*1024;
    }
    struct pollfd w={fd,POLLIN,0};
    if (poll(&w,1,5)<0 && errno!=EINTR) {failed=1;break;}
  }
  printf("OWL action TX=%u parsed RX=%u rejected RX=%u valid-peer events=%u\n",sent,parsed,rejected,valid);
  if (valid && parsed) puts("P3c1 OWL peer discovery PASS");
  else puts("P3c1 OWL peer not confirmed (no nearby AWDL peer or incompatible channel/parser)");
  fflush(stdout);
  awdl_peers_free(s.peers.peers);
  close(fd);
  return failed || !sent ? 1 : 0;
}
