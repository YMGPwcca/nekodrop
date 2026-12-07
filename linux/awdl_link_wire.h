/* SPDX-License-Identifier: MIT */
#pragma once
#include "radio_link.h"
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "The NekoDrop radio protocol requires little endian"
#endif
#define NEKO_LINK_EOF (-2)
struct neko_link_packet {
  struct radio_link_header header;
  uint8_t payload[RADIO_LINK_MAX_PAYLOAD];
};
/* Linux transport only: one radio_link record per SOCK_SEQPACKET datagram.
 * Returns 1 on success, 0 on EAGAIN, -1 on error, -2 on EOF (recv only). */
static inline int neko_link_send(int fd, uint16_t type, const void *data, size_t len) {
  if (len > RADIO_LINK_MAX_PAYLOAD || (len && !data)) { errno=EINVAL; return -1; }
  struct radio_link_header h = {type,0,(uint32_t)len};
  struct iovec iov[2];
  iov[0].iov_base=&h; iov[0].iov_len=sizeof(h);
  iov[1].iov_base=(void *)data; iov[1].iov_len=len;
  struct msghdr m;
  memset(&m,0,sizeof(m)); m.msg_iov=iov; m.msg_iovlen=len?2:1;
  ssize_t n;
  do { n=sendmsg(fd,&m,MSG_DONTWAIT|MSG_NOSIGNAL); } while (n<0 && errno==EINTR);
  if (n<0) return errno==EAGAIN || errno==EWOULDBLOCK ? 0 : -1;
  if ((size_t)n!=sizeof(h)+len) { errno=EIO; return -1; }
  return 1;
}
static inline int neko_link_recv(int fd, struct neko_link_packet *p) {
  struct iovec iov[2];
  iov[0].iov_base=&p->header; iov[0].iov_len=sizeof(p->header);
  iov[1].iov_base=p->payload; iov[1].iov_len=sizeof(p->payload);
  struct msghdr m;
  memset(&m,0,sizeof(m)); m.msg_iov=iov; m.msg_iovlen=2;
  ssize_t n;
  do { n=recvmsg(fd,&m,MSG_DONTWAIT|MSG_TRUNC); } while (n<0 && errno==EINTR);
  if (n<0) return errno==EAGAIN || errno==EWOULDBLOCK ? 0 : -1;
  if (!n) return NEKO_LINK_EOF;
  if ((m.msg_flags&MSG_TRUNC) || (size_t)n<sizeof(p->header) ||
      p->header.reserved || p->header.length>RADIO_LINK_MAX_PAYLOAD ||
      (size_t)n!=sizeof(p->header)+p->header.length) { errno=EPROTO; return -1; }
  return 1;
}
static inline int neko_link_valid_fd(int fd) {
  int type=0,domain=0; socklen_t n=sizeof(type);
  if (getsockopt(fd,SOL_SOCKET,SO_TYPE,&type,&n)<0 || type!=SOCK_SEQPACKET) return 0;
  n=sizeof(domain);
  if (getsockopt(fd,SOL_SOCKET,SO_DOMAIN,&domain,&n)<0 || domain!=AF_UNIX) return 0;
  struct sockaddr_storage peer; n=sizeof(peer);
  return getpeername(fd,(struct sockaddr *)&peer,&n)==0;
}
