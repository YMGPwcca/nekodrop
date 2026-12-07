// SPDX-License-Identifier: GPL-2.0-only
// Reproduce the UAPI-first include order of GCC/libstdc++ on Arch.
#include <memory>
#include <linux/types.h>
#include "compat.h"
#include <type_traits>

static_assert(std::is_same_v<__le64, __u64>);
static_assert(sizeof(__le16) == 2 && sizeof(__le32) == 4 && sizeof(__le64) == 8);
static_assert(sizeof(__be16) == 2 && sizeof(__be32) == 4);
static_assert(sizeof(ieee80211_frame) == 24);

int main() {
  const __le64 value = htole64(UINT64_C(0x0123456789abcdef));
  return le64toh(value) == UINT64_C(0x0123456789abcdef) ? 0 : 1;
}
