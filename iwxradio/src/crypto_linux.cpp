// SPDX-License-Identifier: GPL-2.0-only
/* POSIX station crypto backend; same public API as crypto.cpp. */
#include "crypto.h"
#include <nettle/aes.h>
#include <nettle/hmac.h>
#include <nettle/nist-keywrap.h>
#include <nettle/pbkdf2.h>
#include <nettle/sha2.h>
#include <nettle/version.h>
#include <sys/random.h>
#include <cerrno>

#include <algorithm>
#include <climits>
#include <cstring>
#include <limits>

namespace crypto {
namespace {
/* Do not let optimization remove the clearing of transient key material. */
void wipe(void *p, size_t n) {
  volatile auto *bytes = static_cast<volatile uint8_t *>(p);
  while (n--) *bytes++ = 0;
}

#define NEKO_WRAP(bits) \
  case bits / 8: { \
    aes##bits##_ctx ctx{}; \
    if (encrypt) { \
      aes##bits##_set_encrypt_key(&ctx, key); \
      aes##bits##_keywrap(&ctx, iv, tmp.size(), tmp.data(), in); \
    } else { \
      aes##bits##_set_decrypt_key(&ctx, key); \
      ok = aes##bits##_keyunwrap(&ctx, iv, tmp.size(), tmp.data(), in) != 0; \
    } \
    wipe(&ctx, sizeof(ctx)); \
    break; \
  }

bool key_wrap(bool encrypt, const uint8_t *key, size_t key_len, const uint8_t *in,
              size_t len, std::vector<uint8_t> &out) {
  if ((key_len != 16 && key_len != 24 && key_len != 32) || !key || !in ||
      len % 8 || len < (encrypt ? 16u : 24u) || len > INT_MAX - 32) return false;
  const uint8_t iv[8] = {0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6};
  std::vector<uint8_t> tmp(encrypt ? len + 8 : len - 8);
  bool ok = true;
  switch (key_len) {
    NEKO_WRAP(128)
    NEKO_WRAP(192)
    NEKO_WRAP(256)
    default: return false;
  }
  if (ok) out.swap(tmp);
  wipe(tmp.data(), tmp.size());
  return ok;
}
#undef NEKO_WRAP
} // namespace

bool pmk_from_passphrase(const std::string &passphrase, const std::string &ssid, uint8_t pmk[32]) {
  if (!pmk) return false;
  pbkdf2_hmac_sha1(passphrase.size(), reinterpret_cast<const uint8_t *>(passphrase.data()),
      4096, ssid.size(), reinterpret_cast<const uint8_t *>(ssid.data()), 32, pmk);
  return true;
}

bool hmac_sha1(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len, uint8_t out[20]) {
  if ((!key && key_len) || (!data && len) || !out) return false;
  static constexpr uint8_t empty = 0;
  hmac_sha1_ctx ctx{};
  hmac_sha1_set_key(&ctx, key_len, key ? key : &empty);
  if (len) hmac_sha1_update(&ctx, len, data);
#if NETTLE_VERSION_MAJOR >= 4
  hmac_sha1_digest(&ctx, out);
#else
  hmac_sha1_digest(&ctx, 20, out);
#endif
  wipe(&ctx, sizeof(ctx));
  return true;
}

bool hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len, uint8_t out[32]) {
  if ((!key && key_len) || (!data && len) || !out) return false;
  static constexpr uint8_t empty = 0;
  hmac_sha256_ctx ctx{};
  hmac_sha256_set_key(&ctx, key_len, key ? key : &empty);
  if (len) hmac_sha256_update(&ctx, len, data);
#if NETTLE_VERSION_MAJOR >= 4
  hmac_sha256_digest(&ctx, out);
#else
  hmac_sha256_digest(&ctx, 32, out);
#endif
  wipe(&ctx, sizeof(ctx));
  return true;
}

bool prf_sha1(const uint8_t *key, size_t key_len, const char *label, const uint8_t *data,
              size_t data_len, uint8_t *out, size_t out_len) {
  if (!label || (!data && data_len) || (!out && out_len) || out_len > 256u * 20u) return false;
  const size_t label_len = std::strlen(label);
  if (label_len > std::numeric_limits<size_t>::max() - 2 ||
      data_len > std::numeric_limits<size_t>::max() - label_len - 2) return false;
  std::vector<uint8_t> buf(label_len + data_len + 2, 0);
  std::memcpy(buf.data(), label, label_len);
  if (data_len) std::memcpy(buf.data() + label_len + 1, data, data_len);
  for (size_t pos = 0, counter = 0; pos < out_len; ++counter) {
    buf.back() = static_cast<uint8_t>(counter);
    uint8_t digest[20];
    if (!hmac_sha1(key, key_len, buf.data(), buf.size(), digest)) {
      wipe(digest, sizeof(digest));
      return false;
    }
    const size_t n = std::min(sizeof(digest), out_len - pos);
    std::memcpy(out + pos, digest, n);
    wipe(digest, sizeof(digest));
    pos += n;
  }
  return true;
}

bool aes_unwrap(const uint8_t *kek, size_t kek_len, const uint8_t *in, size_t in_len,
                std::vector<uint8_t> &out) {
  return key_wrap(false, kek, kek_len, in, in_len, out);
}

bool aes_wrap(const uint8_t *kek, size_t kek_len, const uint8_t *in, size_t in_len,
              std::vector<uint8_t> &out) {
  return key_wrap(true, kek, kek_len, in, in_len, out);
}

bool sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
  if ((!data && len) || !out) return false;
  sha256_ctx ctx{};
  sha256_init(&ctx);
  if (len) sha256_update(&ctx, len, data);
#if NETTLE_VERSION_MAJOR >= 4
  sha256_digest(&ctx, out);
#else
  sha256_digest(&ctx, 32, out);
#endif
  wipe(&ctx, sizeof(ctx));
  return true;
}

bool aes_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
  if (!key || !in || !out) return false;
  aes128_ctx ctx{};
  aes128_set_encrypt_key(&ctx, key);
  aes128_encrypt(&ctx, 16, out, in);
  wipe(&ctx, sizeof(ctx));
  return true;
}

bool random_bytes(uint8_t *out, size_t len) {
  if (!out && len) return false;
  while (len) {
    const auto got = getrandom(out, std::min<size_t>(len, 256), 0);
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) return false;
    out += got;
    len -= static_cast<size_t>(got);
  }
  return true;
}
} // namespace crypto
