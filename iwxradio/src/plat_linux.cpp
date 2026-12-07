// SPDX-License-Identifier: GPL-2.0-only
#include "plat.h"

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <limits>
#include <thread>

uint64_t now_us() {
  using namespace std::chrono;
  return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

void delay_us(unsigned us) {
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + microseconds(us);
  if (us >= 2000) {
    std::this_thread::sleep_until(deadline);
  }
  while (steady_clock::now() < deadline) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
  }
}

void plat_fence() { std::atomic_thread_fence(std::memory_order_seq_cst); }

bool plat_read_file(const std::string &path, std::vector<uint8_t> &out, std::string &error) {
  out.clear();
  error.clear();
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) {
    error = "cannot open " + path;
    return false;
  }
  const auto end = file.tellg();
  if (end < 0 || static_cast<uintmax_t>(end) > std::numeric_limits<std::streamsize>::max() ||
      static_cast<uintmax_t>(end) > out.max_size()) {
    error = "invalid file size: " + path;
    return false;
  }
  std::vector<uint8_t> bytes(static_cast<size_t>(end));
  file.seekg(0);
  if (!file || (!bytes.empty() && !file.read(reinterpret_cast<char *>(bytes.data()),
                                             static_cast<std::streamsize>(bytes.size())))) {
    error = "short read from " + path;
    return false;
  }
  out.swap(bytes);
  return true;
}

int plat_snprintf(char *buf, size_t size, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  const int n = std::vsnprintf(buf, size, fmt, ap);
  va_end(ap);
  return n;
}
