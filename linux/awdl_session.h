/* SPDX-License-Identifier: MIT */
#pragma once
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct neko_session_limits {
  unsigned seconds, action_limit, data_limit, radio_seconds;
};
static inline struct neko_session_limits neko_limits(int extended) {
  struct neko_session_limits v = {20,300,64,30};
  if (extended) { v.seconds=60;v.action_limit=900;v.data_limit=256;v.radio_seconds=70; }
  return v;
}
static inline int neko_long_discovery(void) {
  const char *mode=getenv("NEKO_AWDL_LONG_DISCOVERY");
  return mode && !strcmp(mode,"1");
}
/* One-byte, one-way notification over a private inherited supervisor pipe. */
static inline int neko_signal_ready(int fd) {
  struct stat st;
  if(fd<3 || fstat(fd,&st)<0 || !S_ISFIFO(st.st_mode)) return 0;
  ssize_t n;
  do { n=write(fd,"R",1); } while(n<0 && errno==EINTR);
  return n==1;
}
