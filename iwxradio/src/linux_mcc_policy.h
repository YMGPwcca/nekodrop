// SPDX-License-Identifier: MIT
#pragma once
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace neko::mcc {
// Firmware enum: NEW=0, SAME=1, INVALID=2, NVM_DISABLED=3,
// ILLEGAL=4, LOW_PRIORITY=5. Never treat a refusal as a channel map.
constexpr int profile_error(uint32_t status, uint32_t count, std::string_view domain) {
  if (status >= 2 && status <= 5) return EACCES;
  if (status > 1 || count == 0 || count > 256 || domain.size() != 2) return EPROTO;
  if (domain == "00") return 0;
  if (domain == "ZZ" || domain[0] < 'A' || domain[0] > 'Z' ||
      domain[1] < 'A' || domain[1] > 'Z') return EPROTO;
  return 0;
}
// Validate length before decoding any channel word. This also avoids an
// overflowing count * sizeof(uint32_t) on a malformed reply.
constexpr bool profile_size(size_t payload, size_t header, uint32_t count) {
  return payload >= header && count <= 256 &&
         payload - header == size_t(count) * sizeof(uint32_t);
}
constexpr bool may_refresh(int error) { return error == EACCES; }
} // namespace neko::mcc
