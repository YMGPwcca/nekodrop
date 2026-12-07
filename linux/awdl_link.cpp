// SPDX-License-Identifier: GPL-2.0-only
#include "iwx.h"
#include "iwxreg.h"
#include "plat.h"
#include "crypto.h"
#include "awdl_fcs.h"
#include "awdl_link_wire.h"
#include "awdl_action_policy.h"

#include <array>
#include <memory>
#include <span>
#include <string>

// Experimental fixed-channel action exchange. No data frame injection,
// public socket, regulatory override, TAP or network association.
bool IwxDevice::linux_awdl_link(int fd, std::string &error) {
  namespace link = neko::awdl_link;
  if (fd<3 || !neko_link_valid_fd(fd)) {
    error="AWDL needs a private inherited Unix seqpacket socket"; return false;
  }
  struct ucred peer{};
  socklen_t peer_len=sizeof(peer);
  if (getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&peer,&peer_len)<0 || peer.uid!=0) {
    error="AWDL socketpair must be created by the privileged supervisor"; return false;
  }
  static_assert(IWX_NVM_CHANNEL_VALID==1 && IWX_NVM_CHANNEL_ACTIVE==8);
  auto radio_ok=[&] {
    check_health();
    const auto gp=rd(IWX_CSR_GP_CNTRL);
    return healthy() && _lar_enabled && !_current_mcc.empty() &&
           link::allowed_channel(channel_flags(link::channel)) &&
           gp!=UINT32_MAX && (gp&IWX_CSR_GP_CNTRL_REG_FLAG_HW_RF_KILL_SW);
  };
  if (!radio_ok() || _tx_stats.submitted) {
    error="AWDL channel 6 is not permitted or firmware unhealthy"; return false;
  }
  link::Mac initial{};
  if (!crypto::random_bytes(initial.data(),initial.size())) {
    error="listener address RNG failed"; return false;
  }
  initial[0]=static_cast<uint8_t>((initial[0]|2)&~1);
  if (!start_monitor(link::channel,20,initial.data()) ||
      !_phy_added || !_mac_added || !_binding_added || !_sta_added || !_queue_enabled) {
    error="AWDL listener initialization failed"; return false;
  }
  radio_link_hello hello{RADIO_LINK_VERSION,link::channel,20,{0,0}};
  if (neko_link_send(fd,RADIO_LINK_HELLO,&hello,sizeof(hello))!=1) {
    error="AWDL HELLO send failed"; return false;
  }

  struct LinkState {
    link::Mac address{};
    bool filter=false,addr=false,ch=false,ready=false;
    unsigned forwarded=0,dropped=0;
    bool io_error=false;
  };
  auto state=std::make_shared<LinkState>();
  set_rx_handler([state,fd](const RxFrame &f) {
    if (!state->ready || f.channel!=link::channel || !f.data || f.len<40) return;
    const size_t len=awdl::strip_valid_fcs(f.data,f.len);
    if (!link::action({f.data,len}) ||
        std::equal(state->address.begin(),state->address.end(),f.data+10)) return;
    // Do not forward other clients' unicast frames.
    if (!(f.data[4]&1) &&
        !std::equal(state->address.begin(),state->address.end(),f.data+4)) return;
    std::array<uint8_t,10+link::max_action> out{};
    out[2]=10; out[4]=0x22; out[9]=static_cast<uint8_t>(f.dbm);
    std::copy_n(f.data,len,out.begin()+10);
    const int r=neko_link_send(fd,RADIO_LINK_RX,out.data(),10+len);
    if (r==1) ++state->forwarded;
    else if (r==0) ++state->dropped;
    else if (errno!=EPIPE && errno!=ECONNRESET) state->io_error=true;
  });

  bool eof=false;
  const bool exchange=[&]() -> bool {
    const uint64_t end=now_us()+30000000;
    const uint64_t handshake_end=now_us()+5000000;
    uint64_t last_tx=0;
    neko_link_packet p{};
    while (now_us()<end) {
      if (!radio_ok() || state->io_error) {
        error="AWDL radio health, regulatory or socket failure"; return false;
      }
      if (!state->ready && now_us()>=handshake_end) {
        error="AWDL control handshake timeout"; return false;
      }
      bool busy=poll()>0;
      for (unsigned i=0;i<32;++i) {
        const int r=neko_link_recv(fd,&p);
        if (r==0) break;
        if (r==NEKO_LINK_EOF) { eof=true; return true; }
        if (r<0) { error="malformed AWDL link record or socket failure"; return false; }
        busy=true;
        const std::span<const uint8_t> data(p.payload,p.header.length);
        switch (p.header.type) {
          case RADIO_LINK_SET_BSSID_FILTER:
            if (data.size()!=6 || !std::equal(link::bssid.begin(),link::bssid.end(),data.begin())) {
              error="AWDL filter must be the standard AWDL BSSID"; return false;
            }
            state->filter=true; break;
          case RADIO_LINK_SET_ADDRESS:
            if (state->addr || !link::local_mac(data) || !set_address(data.data())) {
              error="AWDL listener address rejected"; return false;
            }
            std::copy(data.begin(),data.end(),state->address.begin()); state->addr=true; break;
          case RADIO_LINK_SET_CHANNEL:
            if (data.size()!=1 || data[0]!=link::channel) {
              error="AWDL initial probe is fixed to channel 6"; return false;
            }
            state->ch=true; break;
          case RADIO_LINK_TX: {
            const auto f=link::tx_action(data,state->address);
            const uint64_t now=now_us();
            // Bound action traffic: at most one per 10 ms, 300 per session.
            if (!state->ready || f.empty() || !radio_ok() ||
                (last_tx && now-last_tx<10000) || _tx_stats.submitted>=300) {
              error="AWDL action TX rejected by session policy"; return false;
            }
            TxRate rate; rate.kind=TxRate::Legacy; rate.mbps_x2=12;
            if (!transmit(f.data(),f.size(),rate)) {
              error="AWDL action TX submission failed"; return false;
            }
            last_tx=now;
            break;
          }
          default:
            error="unexpected AWDL link message"; return false;
        }
        if (!state->ready && state->filter && state->addr && state->ch) {
          state->ready=true;
          _log("P3c1 radio link v3: HELLO/filter/address/channel handshake PASS");
        }
      }
      if (!busy) delay_us(100);
    }
    error="AWDL client did not close before session deadline"; return false;
  }();
  set_rx_handler({});
  const uint64_t drain=now_us()+1000000;
  while (exchange && healthy() && _dataq.queued && now_us()<drain) {
    check_health(); poll(); delay_us(100);
  }
  check_health();
  _log("P3c1 radio TX submitted="+std::to_string(_tx_stats.submitted)+
       " completed="+std::to_string(_tx_stats.completed)+
       " successful="+std::to_string(_tx_stats.acked)+
       " failed="+std::to_string(_tx_stats.failed)+
       " AWDL RX forwarded="+std::to_string(state->forwarded)+
       " dropped="+std::to_string(state->dropped));
  if (!exchange) return false;
  if (!eof || !state->ready || !healthy() || _dataq.queued || _cmdq.queued ||
      !_tx_stats.submitted || !_tx_stats.acked ||
      _tx_stats.completed!=_tx_stats.submitted || state->io_error || state->dropped) {
    error="AWDL radio link did not complete cleanly"; return false;
  }
  _log("P3c1 real OWL action TX and radio link PASS; peer validation is reported by OWL");
  return true;
}
