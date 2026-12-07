// SPDX-License-Identifier: GPL-2.0-only
#include "tap_linux.h"
#include <cstdlib>
#include <iostream>
#include <sys/socket.h>
#include <unistd.h>
static void check(bool ok,const char *why) {if(!ok){std::cerr<<why<<'\n';std::exit(1);}}
int main(){
  TapAdapter tap;std::string error;std::vector<uint8_t> frame;
  check(!tap.open("nekosta0",error),"missing fd accepted");
  check(!tap.open("eth0",error),"unexpected name accepted");
  int s[2];check(socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK,0,s)==0,"socketpair");
  auto n=std::to_string(s[0]);setenv("NEKO_STA_TAP_FD",n.c_str(),1);
  check(!tap.open("nekosta0",error),"non-TAP fd accepted");
  check(!tap.is_open()&&!tap.set_connected(true)&&!tap.read(frame,0),"closed TAP accepted");
  check(!tap.write(nullptr,14)&&!tap.write_eth(nullptr,nullptr,0,nullptr,0),"invalid write accepted");
  check(tap.write_stats().failed==2,"failed writes counted");
  close(s[0]);close(s[1]);unsetenv("NEKO_STA_TAP_FD");
  std::cout<<"Linux station TAP descriptor policy PASS\n";
}
