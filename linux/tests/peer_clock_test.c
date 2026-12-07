/* SPDX-License-Identifier: MIT */
#include "awdl_peer_clock.h"
#include <stdio.h>
#include <stdlib.h>
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"FAIL: %s\n",why);exit(1);}}
int main(void){
  uint8_t f[117]={0};f[0]=0xd0;f[10]=2;
  f[40]=4;f[41]=33;f[44]=32;f[48]=16;f[70]=4;f[72]=32;
  f[76]=18;f[77]=38;f[79]=15;f[80]=3;f[82]=3;f[83]=f[84]=255;
  f[85+8*2]=6;f[85+10*2]=149;
  struct neko_peer_clock c;
  check(neko_clock_parse(f,sizeof(f),1000000,&c),"decode sync and sequence");
  check(c.aw==32 && c.countdown==32 && c.channel[8]==6,"peer-specific phase");
  check(neko_clock_window(&c,1000000,6,16,0),"peer rendezvous on ch6 slot 8");
  check(!neko_clock_window(&c,1000000,6,16,1),"not a common multicast slot");
  check(!neko_clock_window(&c,1000000,149,16,0),"different channel");
  check(!neko_clock_window(&c,1000000+20000,6,16,0),"end guard");
  check(neko_clock_window(&c,1000000+2*NEKO_EAW_US,149,16,1),"common slot 10");
  check(!neko_clock_window(&c,1000000+NEKO_CLOCK_TTL_US,6,0,0),"stale");
  check(!neko_clock_window(&c,999999,6,0,0),"future sample");
  check(!neko_clock_window(&c,1000000,6,32,0),"invalid guard");
  c.aw=65532;c.channel[0]=6;check(neko_clock_window(&c,1000000+NEKO_EAW_US,6,16,1),"AW counter wrap");
  for(size_t n=0;n<sizeof(f);++n) check(!neko_clock_parse(f,n,1000000,&c),"truncation");
  f[44]=65;check(!neko_clock_parse(f,sizeof(f),1000000,&c),"bad countdown");f[44]=32;
  f[70]=0;check(!neko_clock_parse(f,sizeof(f),1000000,&c),"bad presence");f[70]=4;
  f[80]=2;check(!neko_clock_parse(f,sizeof(f),1000000,&c),"bad encoding");f[80]=3;
  struct neko_clock_table t;memset(&t,0,sizeof(t));
  neko_clock_record(&t,f,sizeof(f),1000000);
  check(t.samples==1 && neko_clock_find(&t,f+10,1000000),"record");
  check(!neko_clock_find(&t,f+10,3000000),"expired lookup");
  f[11]=1;neko_clock_record(&t,f,sizeof(f),1000001);
  check(t.samples==2 && neko_clock_find(&t,f+10,1000001),"separate peers");
  f[44]=40;neko_clock_record(&t,f,sizeof(f),1000002);
  const struct neko_peer_clock *p=neko_clock_find(&t,f+10,1000002);
  check(p && p->countdown==40 && p->received==1000002,"refresh same peer");
  for(unsigned i=2;i<40;++i){f[11]=(uint8_t)i;neko_clock_record(&t,f,sizeof(f),1000000+i);}
  f[11]=0;check(!neko_clock_find(&t,f+10,1000050),"bounded eviction");
  f[11]=39;check(neko_clock_find(&t,f+10,1000050)!=NULL,"new peer retained");
  puts("AWDL independent peer clock fixture PASS");return 0;
}
