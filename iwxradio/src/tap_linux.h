// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Single radio-thread TAP adapter. The supervisor owns interface creation
// and network configuration; this class only adopts its private TAP fd.
class TapAdapter {
public:
  ~TapAdapter();
  TapAdapter() = default;
  TapAdapter(const TapAdapter &) = delete;
  TapAdapter &operator=(const TapAdapter &) = delete;
  bool open(const std::string &wanted, std::string &error);
  void set_write_threads(unsigned) {} // Linux uses bounded nonblocking writes.
  bool is_open() const { return fd_ >= 0; }
  const std::array<uint8_t,6> &mac() const { return mac_; }
  const std::string &name() const { return name_; }
  bool set_connected(bool up);
  bool read(std::vector<uint8_t> &frame,unsigned timeout_ms);
  bool write(const uint8_t *frame,size_t len);
  bool write_eth(const uint8_t *da,const uint8_t *sa,uint16_t ethertype,
                 const uint8_t *payload,size_t len);
  struct WriteStats {
    uint64_t writes=0,total_us=0,max_us=0,queued_max=0,drops=0,failed=0;
  };
  WriteStats write_stats() const { return stats_; }
private:
  int fd_=-1;
  bool connected_=false;
  std::array<uint8_t,6> mac_{};
  std::string name_;
  WriteStats stats_{};
};
