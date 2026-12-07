// SPDX-License-Identifier: GPL-2.0-only
#include "plat.h"
#include "crypto.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <unistd.h>

namespace {
void check(bool ok, const char *name) {
  if (!ok) throw std::runtime_error(name);
}
std::vector<uint8_t> hex(std::string_view s) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i < s.size(); i += 2)
    out.push_back(static_cast<uint8_t>(std::stoul(std::string(s.substr(i, 2)), nullptr, 16)));
  return out;
}
template <size_t N> void equal(const uint8_t (&out)[N], std::string_view expected, const char *name) {
  const auto bytes = hex(expected);
  check(bytes.size() == N && std::equal(bytes.begin(), bytes.end(), out), name);
}
void platform() {
  auto start = now_us();
  delay_us(100);
  check(now_us() - start >= 100, "short delay");
  start = now_us();
  delay_us(2350);
  check(now_us() - start >= 2350, "long delay");
  plat_fence();
  char buf[8];
  check(plat_snprintf(buf, sizeof(buf), "%s:%d", "ok", 42) == 5 &&
        std::string_view(buf) == "ok:42", "format");
  char pattern[] = "/tmp/nekodrop-p0-XXXXXX";
  const char *dir = mkdtemp(pattern);
  check(dir != nullptr, "mkdtemp");
  const auto root = std::filesystem::path(dir);
  struct Cleanup { std::filesystem::path p; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(p, ec); } } guard{root};
  const auto path = root / "firmware.bin";
  const std::array<uint8_t, 5> data{0, 1, 2, 0xfe, 0xff};
  { std::ofstream file(path, std::ios::binary); file.write(reinterpret_cast<const char *>(data.data()), data.size()); }
  std::vector<uint8_t> bytes;
  std::string err;
  check(plat_read_file(path.string(), bytes, err) && std::equal(data.begin(), data.end(), bytes.begin(), bytes.end()), "file read");
  check(!plat_read_file((root / "absent").string(), bytes, err) && bytes.empty() && !err.empty(), "missing file");
  { std::ofstream empty(root / "empty"); }
  check(plat_read_file((root / "empty").string(), bytes, err) && bytes.empty() && err.empty(), "empty file");
}
void crypto_tests() {
  uint8_t pmk[32];
  check(crypto::pmk_from_passphrase("password", "IEEE", pmk), "PMK call");
  equal(pmk, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", "WPA PMK vector");
  std::array<uint8_t, 20> key{}; key.fill(0x0b);
  const auto *hi = reinterpret_cast<const uint8_t *>("Hi There");
  uint8_t sha1[20], sha256[32];
  check(crypto::hmac_sha1(key.data(), key.size(), hi, 8, sha1), "HMAC SHA1 call");
  equal(sha1, "b617318655057264e28bc0b6fb378c8ef146be00", "RFC 2202 HMAC SHA1");
  check(crypto::hmac_sha256(key.data(), key.size(), hi, 8, sha256), "HMAC SHA256 call");
  equal(sha256, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", "RFC 4231 HMAC SHA256");
  check(crypto::sha256(reinterpret_cast<const uint8_t *>("abc"), 3, sha256), "SHA256 call");
  equal(sha256, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA256 abc");
  const auto kek = hex("000102030405060708090a0b0c0d0e0f");
  const auto plain = hex("00112233445566778899aabbccddeeff");
  std::vector<uint8_t> wrapped, unwrapped;
  check(crypto::aes_wrap(kek.data(), kek.size(), plain.data(), plain.size(), wrapped), "wrap call");
  check(wrapped == hex("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5"), "RFC 3394 wrap");
  check(crypto::aes_unwrap(kek.data(), kek.size(), wrapped.data(), wrapped.size(), unwrapped) && unwrapped == plain, "RFC 3394 unwrap");
  wrapped[0] ^= 1;
  unwrapped.clear();
  check(!crypto::aes_unwrap(kek.data(), kek.size(), wrapped.data(), wrapped.size(), unwrapped) && unwrapped.empty(), "reject corrupt wrap");
  uint8_t block[16];
  check(crypto::aes_encrypt_block(kek.data(), plain.data(), block), "AES block call");
  equal(block, "69c4e0d86a7b0430d8cdb78070b4c55a", "FIPS 197 AES block");
  uint8_t prf[64];
  check(crypto::prf_sha1(kek.data(), kek.size(), "Pairwise key expansion", reinterpret_cast<const uint8_t *>("linux-port"), 10, prf, sizeof(prf)), "PRF call");
  equal(prf, "445d67dfa02f2043d6f1e0564d8eee5d5bae3b952f7ac8d43a948f7a8bedcd2919150ea497cddcf35dc551b56c4fda508858da1d15eedf8b10a86eb67c22c531", "IEEE 802.11 PRF fixture");
  check(!crypto::prf_sha1(kek.data(), kek.size(), "x", nullptr, 0, prf, 5121), "reject PRF counter overflow");
  std::array<uint8_t, 32> random{};
  check(crypto::random_bytes(random.data(), random.size()), "system RNG");
  check(crypto::random_bytes(nullptr, 0), "empty RNG");
}
} // namespace
int main() {
  try {
    platform();
    crypto_tests();
    std::cout << "Linux platform and crypto checks passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
  }
}
