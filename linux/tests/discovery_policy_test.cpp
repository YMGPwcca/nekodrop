/* SPDX-License-Identifier: MIT */
#include "awdl_discovery_policy.h"
#include <stdio.h>
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"FAIL: %s\n",why);exit(1);}}
int main(void){
  check(neko_channel(NULL)==6 && neko_channel("6")==6 && neko_channel("44")==44 && neko_channel("149")==149,"channel selection");
  check(!neko_channel("") && !neko_channel("36") && !neko_channel("52") && !neko_channel("044") && !neko_channel("149 "),"invalid channels");
  check(neko_bt_coex(NULL)==3 && neko_bt_coex("1")==1 && neko_bt_coex("2")==2 && neko_bt_coex("3")==3,"coexistence modes");
  check(!neko_bt_coex("0") && !neko_bt_coex("4") && !neko_bt_coex("-1"),"invalid coexistence modes");
  check(neko_channel_valid(1) && !neko_channel_active(1) && !neko_channel_active(8) && neko_channel_active(9),"LAR valid vs active");
  check(neko_opclass(6)==81 && neko_opclass(44)==115 && neko_opclass(149)==124 && !neko_opclass(52),"20MHz operating classes");
  puts("AWDL discovery channel/coexistence policy PASS");return 0;
}
