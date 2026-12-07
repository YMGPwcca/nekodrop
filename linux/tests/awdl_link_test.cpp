// SPDX-License-Identifier: GPL-2.0-only
#include "awdl_link_wire.h"
#include "awdl_action_policy.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
using namespace neko::awdl_link;
static void check(bool ok,const char *why) { if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);} }
int main(){
  static_assert(sizeof(radio_link_header)==8 && sizeof(radio_link_hello)==8);
  int fd[2];check(socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,fd)==0,"socketpair");
  check(neko_link_valid_fd(fd[0]),"valid socket");
  neko_link_packet p{};
  check(neko_link_recv(fd[1],&p)==0,"empty nonblocking socket");
  radio_link_hello h{RADIO_LINK_VERSION,6,20,{0,0}};
  check(neko_link_send(fd[0],RADIO_LINK_HELLO,&h,sizeof(h))==1,"HELLO send");
  check(neko_link_recv(fd[1],&p)==1 && p.header.type==RADIO_LINK_HELLO && p.header.length==8 && !memcmp(p.payload,&h,8),"HELLO round trip");
  const Mac self{2,1,2,3,4,5};
  std::vector<uint8_t> f(9+43);f[2]=9;f[4]=4;f[8]=24;f[9]=0xd0;
  std::copy(broadcast.begin(),broadcast.end(),f.begin()+13);
  std::copy(self.begin(),self.end(),f.begin()+19);
  std::copy(bssid.begin(),bssid.end(),f.begin()+25);
  f[33]=0x7f;f[35]=0x17;f[36]=0xf2;f[37]=8;f[39]=3;
  check(tx_action(f,self).size()==43,"OWL radiotap and MIF");
  check(neko_link_send(fd[0],RADIO_LINK_TX,f.data(),f.size())==1 && neko_link_recv(fd[1],&p)==1,"TX transport");
  check(tx_action({p.payload,p.header.length},self).size()==43,"TX decode");
  f[19]^=2;check(tx_action(f,self).empty(),"wrong source");f[19]^=2;
  f[50]=1;check(tx_action(f,self).empty(),"bad TLV length");f[50]=0;
  f[9]=0xc0;check(tx_action(f,self).empty(),"deauth blocked");f[9]=0xd0;
  check(local_mac(self)&&!local_mac(broadcast)&&allowed_channel(9)&&!allowed_channel(1),"address/channel gates");
  radio_link_header bad{RADIO_LINK_TX,0,99};check(send(fd[0],&bad,sizeof(bad),0)==sizeof(bad)&&neko_link_recv(fd[1],&p)==-1,"truncated record");
  bad={RADIO_LINK_TX,1,0};check(send(fd[0],&bad,sizeof(bad),0)==sizeof(bad)&&neko_link_recv(fd[1],&p)==-1,"reserved bits");
  std::vector<uint8_t> huge(sizeof(bad)+RADIO_LINK_MAX_PAYLOAD+1);
  check(send(fd[0],huge.data(),huge.size(),0)==(ssize_t)huge.size()&&neko_link_recv(fd[1],&p)==-1,"oversized datagram");
  check(neko_link_send(fd[0],RADIO_LINK_RX,huge.data(),huge.size())==-1,"oversized send");
  close(fd[0]);check(neko_link_recv(fd[1],&p)==NEKO_LINK_EOF,"EOF");
  check(neko_link_send(fd[1],RADIO_LINK_TX,nullptr,0)==-1,"closed peer no SIGPIPE");close(fd[1]);
  std::puts("AWDL link wire/action policy PASS");
}
