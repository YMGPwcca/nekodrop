/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rx_diagnostics.h"
#include <stdlib.h>
static void check(int ok,const char *why) { if(!ok){fprintf(stderr,"FAIL: %s\n",why);exit(1);} }
int main(void) {
  struct rx_diagnostics d; rx_diag_init(&d);
  uint8_t p[50]={0}; p[2]=10;p[4]=0x22;p[10]=0xd0;p[9]=(uint8_t)-79;p[39]=0x10;p[40]=3;
  check(!rx_diag_begin(&d,p,49,0x10),"short envelope");
  check(rx_diag_begin(&d,p,sizeof(p),0x10),"valid envelope");rx_diag_result(&d,5);
  p[9]=(uint8_t)-31;p[39]=0x20;p[40]=0;
  check(rx_diag_begin(&d,p,sizeof(p),0x10),"version metadata");rx_diag_result(&d,1);
  p[39]=0x10;p[40]=3;
  check(rx_diag_begin(&d,p,sizeof(p),0x10),"TLV case");rx_diag_tlv(&d,18,7);rx_diag_result(&d,-3);
  check(rx_diag_begin(&d,p,sizeof(p),0x10),"early failure case");rx_diag_result(&d,-1);
  check(rx_diag_begin(&d,p,sizeof(p),0x10),"OK case");rx_diag_result(&d,0);
  check(d.total==6 && d.bad_envelope==1 && d.header_version_mismatch==1,"frame counters");
  check(d.min_rssi==-79 && d.max_rssi==-31 && d.version[0x10]==4 && d.version[0x20]==1,"signal/version counters");
  check(d.result[8]==1 && d.result[4]==1 && d.result[0]==1 && d.result[2]==1 && d.result[3]==1,"result codes");
  check(d.tlv_error[18]==1 && d.first_tlv_error_len[18]==7 && d.error_without_tlv==1,"TLV counters reset per frame");
  rx_diag_print(&d,stdout);puts("OWL RX diagnostic fixture PASS");return 0;
}
