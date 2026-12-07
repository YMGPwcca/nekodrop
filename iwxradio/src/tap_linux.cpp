// SPDX-License-Identifier: GPL-2.0-only
#include "tap_linux.h"
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

TapAdapter::~TapAdapter() {
  if(fd_>=0) { set_connected(false); ::close(fd_); }
}

bool TapAdapter::open(const std::string &wanted,std::string &error) {
  const auto fail=[&](const char *why){error=why;return false;};
  if(is_open() || wanted!="nekosta0") return fail("expected unopened supervisor TAP nekosta0");
  const char *value=std::getenv("NEKO_STA_TAP_FD");
  char *end=nullptr;errno=0;
  long n=value?std::strtol(value,&end,10):-1;
  if(!value || !*value || errno || !end || *end || n<3 || n>INT_MAX)
    return fail("invalid inherited station TAP descriptor");
  const int src=static_cast<int>(n),flags=fcntl(src,F_GETFL);
  struct ifreq req{};
  if(flags<0 || !(flags&O_NONBLOCK) || ioctl(src,TUNGETIFF,&req)<0 ||
      std::strncmp(req.ifr_name,wanted.c_str(),IFNAMSIZ) ||
      (req.ifr_flags&(IFF_TUN|IFF_TAP|IFF_NO_PI|IFF_MULTI_QUEUE|IFF_VNET_HDR))!=(IFF_TAP|IFF_NO_PI))
    return fail("station descriptor is not the expected nonblocking Ethernet TAP");
  const int sock=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
  if(sock<0) return fail("cannot inspect TAP MAC");
  const bool ok=ioctl(sock,SIOCGIFHWADDR,&req)==0 && req.ifr_hwaddr.sa_family==ARPHRD_ETHER;
  ::close(sock);
  if(!ok) return fail("cannot read Ethernet TAP MAC");
  std::memcpy(mac_.data(),req.ifr_hwaddr.sa_data,mac_.size());
  if((mac_[0]&1) || std::all_of(mac_.begin(),mac_.end(),[](uint8_t b){return !b;}))
    return fail("invalid TAP MAC");
  fd_=fcntl(src,F_DUPFD_CLOEXEC,3);
  if(fd_<0) return fail("cannot duplicate TAP descriptor");
  name_=wanted;
  if(!set_connected(false)) {::close(fd_);fd_=-1;return fail("cannot set station TAP carrier down");}
  return true;
}

bool TapAdapter::set_connected(bool up) {
  int carrier=up?1:0;
  if(fd_<0 || ioctl(fd_,TUNSETCARRIER,&carrier)<0) return false;
  connected_=up;return true;
}

bool TapAdapter::read(std::vector<uint8_t> &frame,unsigned timeout_ms) {
  frame.clear();
  if(fd_<0) return false;
  if(!connected_) return true;
  struct pollfd p{fd_,POLLIN,0};
  int r;do {r=poll(&p,1,static_cast<int>(std::min(timeout_ms,1000u)));}while(r<0&&errno==EINTR);
  if(r<0 || (p.revents&(POLLERR|POLLHUP|POLLNVAL))) return false;
  if(!r || !(p.revents&POLLIN)) return true;
  uint8_t buf[2048];ssize_t n;
  do {n=::read(fd_,buf,sizeof(buf));}while(n<0&&errno==EINTR);
  if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK)) return true;
  if(n<14 || n>1518) return false;
  frame.assign(buf,buf+n);return true;
}

bool TapAdapter::write(const uint8_t *frame,size_t len) {
  if(fd_<0 || !connected_ || !frame || len<14 || len>1518) {++stats_.failed;return false;}
  ssize_t n;do {n=::write(fd_,frame,len);}while(n<0&&errno==EINTR);
  if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK)) {++stats_.drops;return false;}
  if(n!=static_cast<ssize_t>(len)) {++stats_.failed;return false;}
  ++stats_.writes;return true;
}

bool TapAdapter::write_eth(const uint8_t *da,const uint8_t *sa,uint16_t type,
                           const uint8_t *payload,size_t len) {
  if(!da || !sa || (!payload&&len) || len>1504) {++stats_.failed;return false;}
  uint8_t frame[1518];std::memcpy(frame,da,6);std::memcpy(frame+6,sa,6);
  frame[12]=static_cast<uint8_t>(type>>8);frame[13]=static_cast<uint8_t>(type);
  if(len) std::memcpy(frame+14,payload,len);
  return write(frame,len+14);
}
