/* SPDX-License-Identifier: MIT */
#include "awdl_session.h"
#include <stdio.h>
static void check(int ok,const char *s) {if(!ok){fprintf(stderr,"FAIL: %s\n",s);exit(1);}}
int main(void) {
  struct neko_session_limits a=neko_limits(0),b=neko_limits(1);
  check(a.seconds==20 && a.action_limit==300 && a.data_limit==64 && a.radio_seconds==30,"default limits");
  check(b.seconds==60 && b.action_limit==900 && b.data_limit==256 && b.radio_seconds==70,"discovery limits");
  check(!neko_signal_ready(-1) && !neko_signal_ready(1),"invalid descriptors");
  int p[2];check(pipe(p)==0,"private readiness pipe");
  char value=0;check(neko_signal_ready(p[1]) && read(p[0],&value,1)==1 && value=='R',"ready notification");
  close(p[0]);close(p[1]);
  puts("AWDL bounded discovery session policy PASS");return 0;
}
