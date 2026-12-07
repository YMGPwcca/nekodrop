/* SPDX-License-Identifier: MIT */
#include "awdl_target_diag.h"
#include <stdlib.h>
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"FAIL: %s\n",why);exit(1);}}
int main(void){
  struct neko_target_diag d;
  check(neko_target_init(&d,NULL)&&!d.enabled,"disabled by default");
  const char *bad[]={"","02:00:00:00:00","02-00-00-00-00-01","00:00:00:00:00:00","ff:ff:ff:ff:ff:ff","03:00:00:00:00:01","02:00:00:00:00:0g","02:00:00:00:00:01 "};
  for(size_t i=0;i<sizeof(bad)/sizeof(bad[0]);++i) check(!neko_target_init(&d,bad[i])&&!d.enabled,"reject invalid target");
  check(neko_target_init(&d,"02:aa:BB:cc:dd:01")&&d.enabled,"valid operator target");
  uint8_t p[98]={0};p[2]=10;p[4]=0x22;p[9]=(uint8_t)-78;p[10]=0xd0;memcpy(p+20,d.mac,6);
  for(size_t n=0;n<50;++n) check(!neko_target_rx(&d,p,n),"short envelope");
  p[25]^=1;check(!neko_target_rx(&d,p,sizeof(p)),"unrelated source ignored");p[25]^=1;
  p[4]=0;check(!neko_target_rx(&d,p,sizeof(p)),"bad radiotap ignored");p[4]=0x22;
  int kind=neko_target_rx(&d,p,sizeof(p));check(kind==1,"PSF match");neko_target_result(&d,kind,0);
  p[40]=3;p[9]=(uint8_t)-42;kind=neko_target_rx(&d,p,sizeof(p));check(kind==1,"MIF match");neko_target_result(&d,kind,1);
  p[10]=8;kind=neko_target_rx(&d,p,sizeof(p));check(kind==2,"data match");neko_target_result(&d,kind,1);
  check(d.actions==2&&d.psf==1&&d.mif==1&&d.accepted==1&&d.rejected==1&&d.data==1,"separate counters");
  check(d.min_rssi==-78&&d.peak_rssi==-42,"signed RSSI");
  neko_target_report(&d,60);
  puts("AWDL own-peer observation fixture PASS");return 0;
}
