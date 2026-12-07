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
#include "linux_mcc_policy.h"
#include "linux_txpower_v6.h"
#include "wifi_sta.h"
#include "coex_plan.h"
#include <fcntl.h>
#include <climits>
#include <cstdlib>

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <string>
#include <string_view>

// Experimental fixed-channel action exchange, or explicit bounded IPv6 data probe.
// No public socket or regulatory override; station association is opt-in.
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
  StaConfig sta_cfg;
  const char *sta_env=std::getenv("NEKO_STA_CONFIG_FD");
  const char *tap_env=std::getenv("NEKO_STA_TAP_FD");
  const bool concurrent=sta_env && *sta_env;
  if (concurrent || tap_env) {
    char *last=nullptr; errno=0;
    const long n=sta_env?std::strtol(sta_env,&last,10):-1;
    struct stat st{};
    const int required=F_SEAL_SEAL|F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK;
    const int seals=(n>=3 && n<=INT_MAX)?fcntl(static_cast<int>(n),F_GET_SEALS):-1;
    if (!concurrent || !extended || !data_mode || !tap_env ||
        errno || !last || *last || n<3 || n>INT_MAX || n==fd || n==ready_fd ||
        fstat(static_cast<int>(n),&st)<0 || !S_ISREG(st.st_mode) ||
        st.st_size<1 || st.st_size>1024 ||
        seals<0 || (seals&required)!=required) {
      error="invalid sealed station configuration";return false;
    }
    const bool loaded=sta_cfg.load("/proc/self/fd/"+std::to_string(n),error);
    close(static_cast<int>(n));
    if (!loaded || sta_cfg.open || sta_cfg.tap!="nekosta0" || !sta_cfg.has_mac ||
        sta_cfg.max_width!=20 || sta_cfg.he || sta_cfg.block_ack.value_or(true) ||
        sta_cfg.psk_hex.size()!=64 || !sta_cfg.passphrase.empty() ||
        !awdl_plan::router_entry_channel(sta_cfg.channel)) {
      error="unsupported bounded WPA2 station configuration";return false;
    }
    if (sta_cfg.channel>14 && (expected_country.size()!=2 || expected_country=="ZZ" ||
        expected_country[0]<'A' || expected_country[0]>'Z' ||
        expected_country[1]<'A' || expected_country[1]>'Z')) {
      error="5 GHz station requires actual operating country";return false;
    }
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
  const bool needs_country=ch!=6 || (concurrent && sta_cfg.channel>14);
  const bool bounded_power=concurrent && needs_country;
  const char *plan_env=std::getenv("NEKO_STA_REG_PLAN");
  neko::txpower::Plan power_plan;
  if (bounded_power && (!plan_env || !neko::txpower::parse(plan_env,expected_country,ch,sta_cfg.channel,power_plan))) {
    error="missing or invalid kernel regulatory power plan; no TX";return false;
  }
  bool power_armed=!bounded_power;
  const auto country_ok=[&] {
    return !needs_country || (bounded_power ? neko::txpower::domain_ok(power_plan,current_country()) :
                              current_country()==expected_country);
  };
  const auto active_nonradar=[&](uint8_t channel) {
    const auto flags=channel_flags(channel);
    const uint32_t blocked=IWX_NVM_CHANNEL_RADAR |
        (bounded_power ? (IWX_NVM_CHANNEL_DFS|IWX_NVM_CHANNEL_INDOOR_ONLY) : 0u);
    return neko_channel_active(flags) && !(flags&blocked);
  };
  auto station_channel_ok=[&] {
    return !concurrent || (active_nonradar(sta_cfg.channel) && country_ok());
  };
  const auto channels_ok=[&] {
    return active_nonradar(ch) && country_ok() && station_channel_ok();
  };
  auto radio_ok=[&] {
    return hardware_ok() && channels_ok() && power_armed;
  };
  const auto apply_power=[&] {
    if (!bounded_power) return true;
    power_armed=false;
    neko::txpower::Command cmd{};
    const unsigned ver=cmd_version(IWX_LONG_GROUP,IWX_REDUCE_TX_POWER_CMD);
    if (!hardware_ok() || !channels_ok() ||
        !neko::txpower::device_command(ver,power_plan.q8,cmd)) {
      error="unsupported TX power ABI or unauthorized channel profile; no TX";return false;
    }
    if (!nic_lock()) {error="TX power command lock failed";return false;}
    const int err=send_cmd(IWX_REDUCE_TX_POWER_CMD,cmd.data(),cmd.size(),false,nullptr);
    nic_unlock();
    if (err || !hardware_ok() || !channels_ok()) {
      error="firmware device TX power command failed; no TX";return false;
    }
    power_armed=true;
    _log("P4 device TX power v6 command completed: cap="+std::to_string(power_plan.q8/8)+
         " dBm requested; firmware country="+current_country());
    return true;
  };
  if (!hardware_ok() || _tx_stats.submitted || !neko_channel_valid(channel_flags(ch))) {
    error="AWDL requested channel is invalid or firmware unhealthy"; return false;
  }
  if (concurrent && !neko_channel_valid(channel_flags(sta_cfg.channel))) {
    error="station channel invalid in firmware";return false;
  }
  // Do not repeat a denied country request for an independently checked
  // self-managed PHY. Learn the firmware's actual domain passively.
  if (bounded_power && power_plan.actual==power_plan.kernel && current_country()!=expected_country) {
    // A request for the operator's real country, checked against the host
    // PHY by the launcher before PCI takeover. Use the MCC API only, not a
    // fabricated BIOS/ME/Wi-Fi source. Honor the actual firmware reply.
    std::string got;
    _log("P4 requesting declared country through firmware MCC API: "+std::string(expected_country));
    if (!nic_lock()) {error="MCC request lock failed";return false;}
    int err=update_mcc(std::string(expected_country),IWX_MCC_SOURCE_MCC_API,&got);
    if (neko::mcc::may_refresh(err)) {
      // A refusal can also withdraw an old authorization. Ask the
      // firmware for its current complete profile; never restore a cache.
      _log("P4 MCC request refused; query current firmware profile");
      err=update_mcc("ZZ",IWX_MCC_SOURCE_GET_CURRENT,&got);
    }
    nic_unlock();
    if (err) {error="firmware MCC request/current-profile query failed; no TX";return false;}
    if (got!=expected_country)
      _log("P4 MCC API did not establish declared country; try passive scan, still no TX");
  }
  if ((!active_nonradar(ch) && ch!=6) ||
      (concurrent && !station_channel_ok())) {
    // Listen passively on the requested channels only in concurrent mode;
    // do not search unrelated bands for a more permissive country.
    std::vector<uint8_t> scan;
    if (concurrent) {
      if (neko_channel_valid(channel_flags(sta_cfg.channel))) scan.push_back(sta_cfg.channel);
      if (ch!=sta_cfg.channel && neko_channel_valid(channel_flags(ch))) scan.push_back(ch);
    } else {
      for (uint8_t c : {uint8_t(1),uint8_t(6),uint8_t(11),uint8_t(36),uint8_t(40),
                        uint8_t(44),uint8_t(48),uint8_t(149),uint8_t(153),uint8_t(157),uint8_t(161)})
        if (neko_channel_valid(channel_flags(c))) scan.push_back(c);
    }
    _log("AWDL/STA regulatory preflight: requesting firmware passive scan");
    if (scan.empty()) {
      error="no valid channels in current firmware profile; no AWDL/STA TX";return false;
    }
    if (!umac_scan(scan.data(),scan.size(),nullptr,0,hw_address().data())) {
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
  if(!country_ok()) {
    error="firmware country="+current_country()+", declared="+std::string(expected_country)+
          "; not authorized by the checked regulatory plan; no AWDL/STA TX";return false;
  }
  if (!hardware_ok() || !channels_ok()) {
    error="requested AWDL or STA channel remains passive or unavailable; no TX";return false;
  }
  // Before creating either transmitting MAC/PHY context, require the
  // normal Intel device-wide power restriction command to complete.
  if (!apply_power()) return false;
  if (_notice_pending) {
    error="new regulatory notice pending before context creation; no TX";return false;
  }
  StaDeviceOf<IwxDevice> sta_dev(*this);
  std::unique_ptr<WifiStation> station;
  if (concurrent) {
    station=std::make_unique<WifiStation>(sta_dev,[this](const std::string &line){_log(line);});
    if (!station->tap().open(sta_cfg.tap,error) ||
        !std::equal(station->tap().mac().begin(),station->tap().mac().end(),sta_cfg.mac)) {
      error="station TAP missing or MAC mismatch";return false;
    }
    set_station_beside(true);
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
  struct LinkState {
    link::Mac address{};
    bool filter=false,addr=false,ch=false,ready=false;
    unsigned forwarded=0,dropped=0,data_rx=0,data_tx=0;
    bool io_error=false;
  };
  auto state=std::make_shared<LinkState>();
  set_rx_handler([this,state,fd,data_mode,ch,sta=station.get(),&station_channel_ok,&power_armed](const RxFrame &f) {
    if (sta && f.data && f.len>=24 && sta->owns(f)) {
      if (power_armed && !_notice_pending && station_channel_ok()) sta->on_frame(f);
      return;
    }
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

  const auto stop_station=[&] {
    if (!station) return;
    station->tap().set_connected(false);
    if (healthy()) station->stop();
    set_station_beside(false);
  };
  if (station && !station->start(sta_cfg,error)) {
    set_rx_handler({});stop_station();return false;
  }
  radio_link_hello hello{RADIO_LINK_VERSION,ch,20,{0,0}};
  if (neko_link_send(fd,RADIO_LINK_HELLO,&hello,sizeof(hello))!=1) {
    set_rx_handler({});stop_station();
    error="AWDL HELLO send failed"; return false;
  }
  bool eof=false;
  const bool exchange=[&]() -> bool {
    const uint64_t end=now_us()+uint64_t(limits.radio_seconds)*1000000;
    const uint64_t handshake_end=now_us()+5000000;
    const uint64_t join_end=now_us()+14000000;
    bool notified=false,station_running=false;
    WifiStation::State published=WifiStation::State::Idle;
    std::vector<uint8_t> eth;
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
      if (_notice_pending) {
        // The command can poll RX recursively. Keep station callbacks
        // from submitting frames until the new profile is verified.
        if (bounded_power) power_armed=false;
        const bool updated=answer_country_notice(nullptr);
        if (!hardware_ok() || !channels_ok()) {
          error="firmware withdrew AWDL/STA channel authorization";return false;
        }
        if (bounded_power) {
          if (updated) {if(!apply_power()) return false;}
          else power_armed=true; // duplicate notice, no profile change
        }
        if (_notice_pending) continue;
      }
      if (!radio_ok()) {
        error="firmware withdrew AWDL/STA channel authorization";return false;
      }
      if (station) {
        station->tick(now_us());
        const auto current=station->state();
        if (current!=published) {
          published=current;
          _log(std::string("P4 STA state: ")+station->state_name());
        }
        if (current==WifiStation::State::Failed || current==WifiStation::State::Idle ||
            (station_running && current!=WifiStation::State::Running) ||
            (current!=WifiStation::State::Running && now_us()>=join_end)) {
          error="P4 station join/link failed; restore rather than run exclusive";return false;
        }
        if (current==WifiStation::State::Running) {
          station_running=true;
          station->begin_tx_batch();
          for (unsigned i=0;i<16 && sta_ring_queued()<96;++i) {
            if (!station->tap().read(eth,0)) {error="station TAP read failed";return false;}
            if (eth.empty()) break;
            station->on_ethernet(eth.data(),eth.size());busy=true;
          }
          if (station->flush_tx()) busy=true;
        }
        std::vector<uint8_t> ans;
        for (unsigned i=0;i<4 && station->take_addba(ans);++i) {
          TxRate rate;
          if (sta_transmit(ans.data(),ans.size(),rate,ans.size()>1 && (ans[1]&0x40))<0)
            _log("station: could not queue action response");
        }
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
            if (!state->ready || f.empty() || _notice_pending || !radio_ok() ||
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
        }
      }
      if (extended && !notified && state->ready && (!station || station_running)) {
        const bool signaled=neko_signal_ready(ready_fd);
        close(ready_fd);ready_fd=-1;
        if (!signaled) {error="discovery readiness notification failed";return false;}
        notified=true;
        if (station) _log("P4 dual-MAC radio ready; station associated beside AWDL");
        _log("P3c3 radio ready for discovery ("+std::to_string(limits.seconds)+"s)");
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
  if (station) {
    _log("P4 STA Ethernet TX="+std::to_string(station->tx_packets())+
         " RX="+std::to_string(station->rx_packets())+
         " firmware TX="+std::to_string(sta_tx_submitted())+
         " completed-success="+std::to_string(sta_tx_acked())+
         " failed="+std::to_string(sta_tx_failed()));
    stop_station();
    check_health();
  }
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
