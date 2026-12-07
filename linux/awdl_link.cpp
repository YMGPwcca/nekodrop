// SPDX-License-Identifier: GPL-2.0-only
#include "iwx.h"
#include "iwxreg.h"
#include "plat.h"
#include "crypto.h"
#include "awdl_fcs.h"
#include "awdl_link_wire.h"
#include "awdl_action_policy.h"
#include "awdl_ipv6.h"
#include "awdl_session.h"
#include "awdl_discovery_policy.h"
#include <climits>
#include <cstdlib>

#include <array>
#include <memory>
#include <span>
#include <string>
#include <string_view>

// Experimental fixed-channel action exchange, or explicit bounded IPv6 data probe.
// No public socket, regulatory override or infrastructure association.
bool IwxDevice::linux_awdl_link(int fd, std::string &error) {
  namespace link = neko::awdl_link;
  const char *mode=std::getenv("NEKO_AWDL_DATA");
  const bool data_mode=mode && std::string_view(mode)=="1";
  const bool extended=neko_long_discovery();
  const auto limits=neko_limits(extended);
  const unsigned requested=neko_channel(std::getenv("NEKO_AWDL_CHANNEL"));
  if (!requested || (requested!=6 && !extended)) {
    error="5 GHz discovery is opt-in and requires extended discovery mode";return false;
  }
  const uint8_t ch=static_cast<uint8_t>(requested);
  const char *country_env=std::getenv("NEKO_AWDL_REG_COUNTRY");
  const std::string_view expected_country=country_env?country_env:"";
  if(ch!=6 && (expected_country.size()!=2 || expected_country=="ZZ" ||
      expected_country[0]<'A' || expected_country[0]>'Z' ||
      expected_country[1]<'A' || expected_country[1]>'Z')) {
    error="5 GHz requires the actual operating country's two-letter code";return false;
  }
  int ready_fd=-1;
  if (extended) {
    const char *value=std::getenv("NEKO_READY_FD");
    char *end=nullptr; errno=0;
    const long n=value?std::strtol(value,&end,10):-1;
    if (!data_mode || !value || !*value || errno || !end || *end ||
        n<3 || n>INT_MAX || n==fd) {
      error="extended discovery needs data mode and a private readiness pipe"; return false;
    }
    ready_fd=static_cast<int>(n);
  }
  if (fd<3 || !neko_link_valid_fd(fd)) {
    error="AWDL needs a private inherited Unix seqpacket socket"; return false;
  }
  struct ucred peer{};
  socklen_t peer_len=sizeof(peer);
  if (getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&peer,&peer_len)<0 || peer.uid!=0) {
    error="AWDL socketpair must be created by the privileged supervisor"; return false;
  }
  static_assert(IWX_NVM_CHANNEL_VALID==1 && IWX_NVM_CHANNEL_ACTIVE==8);
  auto hardware_ok=[&] {
    check_health();
    const auto gp=rd(IWX_CSR_GP_CNTRL);
    return healthy() && _lar_enabled && !_current_mcc.empty() &&
           gp!=UINT32_MAX && (gp&IWX_CSR_GP_CNTRL_REG_FLAG_HW_RF_KILL_SW);
  };
  auto radio_ok=[&] {
    return hardware_ok() && neko_channel_active(channel_flags(ch)) &&
           (ch==6 || current_country()==expected_country);
  };
  if (!hardware_ok() || _tx_stats.submitted || !neko_channel_valid(channel_flags(ch))) {
    error="AWDL requested channel is invalid or firmware unhealthy"; return false;
  }
  if (!neko_channel_active(channel_flags(ch)) && ch!=6) {
    // Request only a passive firmware scan. Accept only the firmware's own
    // regulatory notices; never request a country or promote passive flags.
    std::vector<uint8_t> scan;
    for (uint8_t c : {uint8_t(1),uint8_t(6),uint8_t(11),uint8_t(36),uint8_t(40),
                      uint8_t(44),uint8_t(48),uint8_t(149),uint8_t(153),uint8_t(157),uint8_t(161)})
      if (neko_channel_valid(channel_flags(c))) scan.push_back(c);
    _log("P3c3 channel "+std::to_string(ch)+" passive; requesting firmware passive regulatory scan");
    if (scan.empty() || !umac_scan(scan.data(),scan.size(),nullptr,0,hw_address().data())) {
      error="passive regulatory scan could not start; no AWDL TX";return false;
    }
    const uint64_t deadline=now_us()+5000000;
    while (now_us()<deadline && hardware_ok() && scan_running()) {
      poll();delay_us(1000);
    }
    if (!hardware_ok() || scan_running() || !scan_succeeded()) {
      if (healthy() && scan_running()) scan_abort();
      error="passive regulatory scan did not complete; no AWDL TX";return false;
    }
    const uint64_t notices=now_us()+500000;
    while (now_us()<notices && hardware_ok()) {
      poll();answer_country_notice(nullptr);delay_us(1000);
    }
    _log("P3c3 regulatory scan result: domain="+current_country()+
         " channel="+std::to_string(ch)+" flags="+std::to_string(channel_flags(ch)));
  }
  if(ch!=6 && current_country()!=expected_country) {
    error="firmware regulatory domain does not match the declared operating country; no AWDL TX";return false;
  }
  if (!radio_ok()) {
    error="requested AWDL channel remains passive or unavailable; no AWDL TX";return false;
  }
  link::Mac initial{};
  if (!crypto::random_bytes(initial.data(),initial.size())) {
    error="listener address RNG failed"; return false;
  }
  initial[0]=static_cast<uint8_t>((initial[0]|2)&~1);
  if (!start_monitor(ch,20,initial.data()) ||
      !_phy_added || !_mac_added || !_binding_added || !_sta_added || !_queue_enabled) {
    error="AWDL listener initialization failed"; return false;
  }
  radio_link_hello hello{RADIO_LINK_VERSION,ch,20,{0,0}};
  if (neko_link_send(fd,RADIO_LINK_HELLO,&hello,sizeof(hello))!=1) {
    error="AWDL HELLO send failed"; return false;
  }

  struct LinkState {
    link::Mac address{};
    bool filter=false,addr=false,ch=false,ready=false;
    unsigned forwarded=0,dropped=0,data_rx=0,data_tx=0;
    bool io_error=false;
  };
  auto state=std::make_shared<LinkState>();
  set_rx_handler([state,fd,data_mode,ch](const RxFrame &f) {
    if (!state->ready || f.channel!=ch || !f.data || f.len<40) return;
    const size_t len=awdl::strip_valid_fcs(f.data,f.len);
    const bool is_data=data_mode && neko_awdl_ipv6(f.data,len,state->address.data(),0);
    if ((!is_data && !link::action({f.data,len})) ||
        std::equal(state->address.begin(),state->address.end(),f.data+10)) return;
    // Do not forward other clients' unicast frames.
    if (!(f.data[4]&1) &&
        !std::equal(state->address.begin(),state->address.end(),f.data+4)) return;
    std::array<uint8_t,10+link::max_action> out{};
    out[2]=10; out[4]=0x22; out[9]=static_cast<uint8_t>(f.dbm);
    std::copy_n(f.data,len,out.begin()+10);
    const int r=neko_link_send(fd,RADIO_LINK_RX,out.data(),10+len);
    if (r==1) { ++state->forwarded; if (is_data) ++state->data_rx; }
    else if (r==0) ++state->dropped;
    else if (errno!=EPIPE && errno!=ECONNRESET) state->io_error=true;
  });

  bool eof=false;
  const bool exchange=[&]() -> bool {
    const uint64_t end=now_us()+uint64_t(limits.radio_seconds)*1000000;
    const uint64_t handshake_end=now_us()+5000000;
    uint64_t last_tx=0;
    unsigned actions=0;
    neko_link_packet p{};
    while (now_us()<end) {
      if (!radio_ok() || state->io_error) {
        error="AWDL radio health, regulatory or socket failure"; return false;
      }
      if (!state->ready && now_us()>=handshake_end) {
        error="AWDL control handshake timeout"; return false;
      }
      bool busy=poll()>0;
      // Honor later firmware regulatory notices before accepting more TX.
      if (answer_country_notice(nullptr) && !radio_ok()) {
        error="firmware withdrew AWDL channel authorization";return false;
      }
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
            if (data.size()!=1 || data[0]!=ch) {
              error="AWDL probe cannot retune during the fixed-channel session"; return false;
            }
            state->ch=true; break;
          case RADIO_LINK_TX: {
            auto f=link::tx_action(data,state->address);
            bool is_data=false;
            if (f.empty() && data_mode && data.size()>=9 &&
                !data[0] && !data[1] && data[2]==9 && !data[3] &&
                data[4]==4 && !data[5] && !data[6] && !data[7] &&
                neko_awdl_ipv6(data.data()+9,data.size()-9,state->address.data(),1)) {
              f=data.subspan(9);is_data=true;
            }
            const uint64_t now=now_us();
            // Keep action-only policy unchanged; bounded opt-in IPv6 data.
            if (!state->ready || f.empty() || !radio_ok() ||
                (last_tx && now-last_tx<10000) ||
                (is_data ? state->data_tx>=limits.data_limit : actions>=limits.action_limit)) {
              error="AWDL TX rejected by session policy"; return false;
            }
            TxRate rate; rate.kind=TxRate::Legacy; rate.mbps_x2=12;
            if (!transmit(f.data(),f.size(),rate)) {
              error="AWDL action TX submission failed"; return false;
            }
            last_tx=now;
            if (is_data) ++state->data_tx; else ++actions;
            break;
          }
          default:
            error="unexpected AWDL link message"; return false;
        }
        if (!state->ready && state->filter && state->addr && state->ch) {
          state->ready=true;
          _log("P3c1 radio link v3: HELLO/filter/address/channel handshake PASS");
          if (extended) {
            const bool signaled=neko_signal_ready(ready_fd);
            close(ready_fd);ready_fd=-1;
            if (!signaled) {error="discovery readiness notification failed";return false;}
            _log("P3c3 radio ready for discovery ("+std::to_string(limits.seconds)+"s)");
          }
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
  if (data_mode) _log("P3c2 radio data TX="+std::to_string(state->data_tx)+
                     " RX forwarded="+std::to_string(state->data_rx));
  if (!exchange) return false;
  if (!eof || !state->ready || !healthy() || _dataq.queued || _cmdq.queued ||
      !_tx_stats.submitted || !_tx_stats.acked ||
      _tx_stats.completed!=_tx_stats.submitted || state->io_error || state->dropped) {
    error="AWDL radio link did not complete cleanly"; return false;
  }
  _log(data_mode ? "P3c2 radio link completed; application results reported separately" :
                   "P3c1 real OWL action TX and radio link PASS; peer validation is reported by OWL");
  return true;
}
