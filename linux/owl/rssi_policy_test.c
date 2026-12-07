/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rssi_policy.h"
#include <stdio.h>
static void check(int ok,const char *why) {
  if(!ok){fprintf(stderr,"FAIL: %s\n",why);exit(1);}
}
int main(void) {
  signed char v=0;
  check(neko_rssi_parse("-85",&v) && v==-85,"requested threshold");
  check(neko_rssi_parse("-90",&v) && v==-90,"lower bound");
  check(neko_rssi_parse("-65",&v) && v==-65,"default bound");
  const char *bad[]={NULL,"","-","-91","-64","85"," -85","-85dBm","-85 ","-99999999999999999999999"};
  for(size_t i=0;i<sizeof(bad)/sizeof(bad[0]);++i)
    check(!neko_rssi_parse(bad[i],&v) && v==-65,"invalid threshold must not change value");
  check(!neko_rssi_parse("-85",NULL),"null output");
  puts("OWL bounded RSSI argument policy PASS");return 0;
}
