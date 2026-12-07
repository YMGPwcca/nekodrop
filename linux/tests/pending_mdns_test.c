/* SPDX-License-Identifier: MIT */
#include "pending_mdns.h"
#include <stdio.h>
#include <stdlib.h>
static void check(int ok,const char *why) {if(!ok){fprintf(stderr,"FAIL: %s\n",why);exit(1);}}
struct ctx {int state,write_result;unsigned writes;};
static int peer(void *p,const uint8_t *mac) {check(mac[0]==2,"source identity");return ((struct ctx *)p)->state;}
static int deliver(void *p,const uint8_t *f,size_t n) {struct ctx *c=p;check(n==74&&f[6]==2,"exact deferred frame");++c->writes;return c->write_result;}
int main(void) {
  struct mdns_pending q={0};struct ctx c={0,1,0};
  uint8_t local[16]={0xfe,0x80},f[74]={0};
  f[6]=2;f[12]=0x86;f[13]=0xdd;f[14]=0x60;f[19]=20;f[20]=17;
  f[38]=0xff;f[39]=2;f[53]=0xfb;
  f[54]=f[56]=0x14;f[55]=f[57]=0xe9;f[59]=20;
  check(mdns_pending_hold(&q,f,sizeof(f),local,1,1),"hold known incomplete peer");
  check(!mdns_pending_drain(&q,2,peer,deliver,&c)&&!c.writes,"no early delivery");
  c.state=1;c.write_result=0;
  check(!mdns_pending_drain(&q,3,peer,deliver,&c)&&c.writes==1&&!q.released,"backpressure retains");
  c.write_result=1;
  check(!mdns_pending_drain(&q,4,peer,deliver,&c)&&q.released==1,"release after validation");
  check(mdns_pending_hold(&q,f,sizeof(f),local,10,1),"hold for expiry");
  check(!mdns_pending_drain(&q,10+MDNS_PENDING_US,peer,deliver,&c)&&q.expired==1,"expired not delivered");
  check(mdns_pending_hold(&q,f,sizeof(f),local,20,1),"hold for missing");c.state=-1;
  check(!mdns_pending_drain(&q,21,peer,deliver,&c)&&q.missing==1,"peer vanished");
  check(mdns_pending_hold(&q,f,sizeof(f),local,22,0),"initially missing peer buffered");
  check(!mdns_pending_drain(&q,23,peer,deliver,&c)&&q.released==1&&q.held_unknown==1,"unknown peer never delivered");
  c.state=0;check(!mdns_pending_drain(&q,24,peer,deliver,&c)&&q.released==1,"still incomplete");
  c.state=1;check(!mdns_pending_drain(&q,25,peer,deliver,&c)&&q.released==2,"deliver only after matching peer validates");
  c.state=-1;check(mdns_pending_hold(&q,f,sizeof(f),local,26,0),"hold another unknown");
  check(!mdns_pending_drain(&q,26+MDNS_PENDING_US,peer,deliver,&c)&&q.expired==2,"unknown expires");
  for(unsigned i=0;i<MDNS_PENDING_SLOTS;++i) check(mdns_pending_hold(&q,f,sizeof(f),local,3000000,1),"bounded hold");
  check(!mdns_pending_hold(&q,f,sizeof(f),local,3000000,1)&&q.full==1,"queue full");
  f[55]=0;check(!mdns_candidate(f,sizeof(f),local),"non-mDNS excluded");
  check(!mdns_candidate(f,73,local),"truncation excluded");
  puts("AWDL deferred mDNS policy fixture PASS");return 0;
}
