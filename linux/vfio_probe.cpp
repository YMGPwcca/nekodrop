// SPDX-License-Identifier: GPL-2.0-only
// P1a: explicit AX210 VFIO transport smoke test; no device MMIO writes or TX.
#include <linux/vfio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace fs = std::filesystem;
namespace {
void require(bool ok, const std::string &msg) {
  if (!ok) throw std::runtime_error(msg);
}
void syscheck(bool ok, const char *what) {
  if (!ok) throw std::runtime_error(std::string(what) + ": " + std::strerror(errno));
}
bool valid_bdf(std::string_view s) {
  if (s.size() != 12 || s[4] != ':' || s[7] != ':' || s[10] != '.') return false;
  for (size_t i : {0u,1u,2u,3u,5u,6u,8u,9u,11u})
    if (std::string_view("0123456789abcdef").find(s[i]) == std::string_view::npos) return false;
  return s[8] <= '1' && s[11] <= '7';
}
std::string word(const fs::path &p) {
  std::ifstream f(p); std::string s;
  require(bool(f >> s), "cannot read " + p.string());
  return s;
}
std::string preflight(const fs::path &root, const std::string &bdf) {
  require(valid_bdf(bdf), "expected canonical PCI BDF (dddd:bb:dd.f)");
  const auto d = root / bdf;
  require(word(d / "vendor") == "0x8086" && word(d / "device") == "0x2725",
          "P1a is restricted to Intel AX210 8086:2725");
  require(fs::canonical(d / "driver").filename() == "vfio-pci", "device must already be bound to vfio-pci");
  std::ifstream resets(d / "reset_method"); std::string first, extra;
  require(bool(resets >> first) && first == "flr" && !(resets >> extra),
          "reset_method must be restricted to flr (no bus reset fallback)");
  const auto g = fs::canonical(d / "iommu_group");
  const auto id = g.filename().string();
  require(!id.empty() && id.find_first_not_of("0123456789") == std::string::npos, "invalid IOMMU group");
  size_t members = 0;
  for (const auto &e : fs::directory_iterator(g / "devices")) {
    require(e.path().filename() == bdf && fs::canonical(e.path()) == fs::canonical(d), "IOMMU group is not isolated");
    ++members;
  }
  require(members == 1, "IOMMU group must contain exactly one device");
  return id;
}
uint32_t le(const uint8_t *p, size_t n) {
  uint32_t v = 0;
  for (size_t i = 0; i < n; ++i) v |= uint32_t(p[i]) << (8 * i);
  return v;
}
// The AX210 BAR also contains MSI-X table/PBA; never access those ranges here.
bool register_access(uint64_t bar_size, uint32_t off, size_t width) {
  return (width == 1 || width == 4) && off % width == 0 &&
         off < 0x2000 && width <= 0x2000u - off &&
         off <= bar_size && width <= bar_size - off;
}
void read_exact(int fd, uint64_t offset, void *buf, size_t len) {
  require(offset <= uint64_t(std::numeric_limits<off_t>::max()) &&
          len <= uint64_t(std::numeric_limits<off_t>::max()) - offset, "VFIO offset overflow");
  ssize_t n;
  do { n = pread(fd, buf, len, static_cast<off_t>(offset)); } while (n < 0 && errno == EINTR);
  syscheck(n >= 0, "VFIO pread");
  require(size_t(n) == len, "short VFIO region read");
}
class Session {
 public:
  Session() = default;
  Session(const Session &) = delete;
  Session &operator=(const Session &) = delete;
  ~Session() { release(); }
  void open(const std::string &bdf) {
    require(container_ == -1, "session cannot be reopened");
    const auto group = preflight("/sys/bus/pci/devices", bdf);
    container_ = ::open("/dev/vfio/vfio", O_RDWR | O_CLOEXEC);
    syscheck(container_ >= 0, "open VFIO container (legacy type1 required)");
    require(ioctl(container_, VFIO_GET_API_VERSION) == VFIO_API_VERSION, "unsupported VFIO API version");
    require(ioctl(container_, VFIO_CHECK_EXTENSION, VFIO_TYPE1v2_IOMMU) > 0, "VFIO type1v2 IOMMU unavailable");
    group_ = ::open(("/dev/vfio/" + group).c_str(), O_RDWR | O_CLOEXEC);
    syscheck(group_ >= 0, "open VFIO group");
    vfio_group_status gs{}; gs.argsz = sizeof(gs);
    syscheck(ioctl(group_, VFIO_GROUP_GET_STATUS, &gs) == 0, "VFIO_GROUP_GET_STATUS");
    require((gs.flags & VFIO_GROUP_FLAGS_VIABLE) && !(gs.flags & VFIO_GROUP_FLAGS_CONTAINER_SET), "group not viable or already attached");
    syscheck(ioctl(group_, VFIO_GROUP_SET_CONTAINER, &container_) == 0, "VFIO_GROUP_SET_CONTAINER");
    syscheck(ioctl(container_, VFIO_SET_IOMMU, VFIO_TYPE1v2_IOMMU) == 0, "VFIO_SET_IOMMU");
    require(ioctl(container_, VFIO_CHECK_EXTENSION, VFIO_DMA_CC_IOMMU) > 0, "coherent DMA not guaranteed by VFIO");
    vfio_iommu_type1_info ii{}; ii.argsz = sizeof(ii);
    syscheck(ioctl(container_, VFIO_IOMMU_GET_INFO, &ii) == 0, "VFIO_IOMMU_GET_INFO");
    require((ii.flags & VFIO_IOMMU_INFO_PGSIZES) && (ii.iova_pgsizes & 4096u), "4 KiB IOMMU pages unavailable");
    require(sysconf(_SC_PAGESIZE) == 4096, "P1a requires 4 KiB host pages");
    device_ = ioctl(group_, VFIO_GROUP_GET_DEVICE_FD, bdf.c_str());
    syscheck(device_ >= 0, "VFIO_GROUP_GET_DEVICE_FD");
    syscheck(fcntl(device_, F_SETFD, FD_CLOEXEC) == 0, "VFIO device CLOEXEC");
    vfio_device_info di{}; di.argsz = sizeof(di);
    syscheck(ioctl(device_, VFIO_DEVICE_GET_INFO, &di) == 0, "VFIO_DEVICE_GET_INFO");
    require((di.flags & VFIO_DEVICE_FLAGS_PCI) && (di.flags & VFIO_DEVICE_FLAGS_RESET), "PCI device with reset required");
    const auto cfg = region(VFIO_PCI_CONFIG_REGION_INDEX);
    require(cfg.size >= 6 && (cfg.flags & VFIO_REGION_INFO_FLAG_READ), "PCI config region unavailable");
    std::array<uint8_t, 6> id{};
    read_exact(device_, cfg.offset, id.data(), id.size());
    require(le(id.data(), 4) == 0x27258086u, "VFIO PCI identity mismatch");
    require(!(le(id.data() + 4, 2) & 4u), "PCI bus mastering already enabled; refusing smoke test");
    bar_ = region(VFIO_PCI_BAR0_REGION_INDEX);
    require(bar_.size == 0x4000 && (bar_.flags & VFIO_REGION_INFO_FLAG_READ), "unexpected AX210 BAR0 layout");
    vfio_irq_info irq{}; irq.argsz = sizeof(irq); irq.index = VFIO_PCI_MSIX_IRQ_INDEX;
    syscheck(ioctl(device_, VFIO_DEVICE_GET_IRQ_INFO, &irq) == 0, "VFIO_DEVICE_GET_IRQ_INFO");
    std::cout << "group=" << group << " bar0=" << bar_.size << " msix=" << irq.count << "\n";
  }
  uint32_t read32(uint32_t off) const {
    require(device_ >= 0 && register_access(bar_.size, off, 4), "invalid BAR read");
    std::array<uint8_t,4> b{}; read_exact(device_, bar_.offset + off, b.data(), b.size());
    return le(b.data(), b.size());
  }
  void map_dma() {
    require(device_ >= 0 && memory_ == MAP_FAILED, "invalid DMA map state");
    memory_ = mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    syscheck(memory_ != MAP_FAILED, "anonymous DMA arena mmap");
    std::memset(memory_, 0, bytes_);
    vfio_iommu_type1_dma_map m{}; m.argsz = sizeof(m);
    m.flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE;
    m.vaddr = reinterpret_cast<uintptr_t>(memory_); m.iova = iova_; m.size = bytes_;
    syscheck(ioctl(container_, VFIO_IOMMU_MAP_DMA, &m) == 0, "VFIO_IOMMU_MAP_DMA (fixed test IOVA)");
    mapped_ = true;
    std::cout << "DMA mapped: " << bytes_ << " bytes at IOVA 0x" << std::hex << iova_ << std::dec << "\n";
  }
  bool release() noexcept {
    // No MMIO writes/BME in this probe. Release device before unpinning memory.
    bool ok = true;
    if (device_ >= 0) { if (::close(device_) != 0) ok = false; device_ = -1; }
    if (mapped_) {
      vfio_iommu_type1_dma_unmap u{}; u.argsz = sizeof(u); u.iova = iova_; u.size = bytes_;
      if (ioctl(container_, VFIO_IOMMU_UNMAP_DMA, &u) != 0 || u.size != bytes_) ok = false;
      mapped_ = false;
    }
    if (group_ >= 0) { if (::close(group_) != 0) ok = false; group_ = -1; }
    if (container_ >= 0) { if (::close(container_) != 0) ok = false; container_ = -1; }
    if (memory_ != MAP_FAILED) { if (munmap(memory_, bytes_) != 0) ok = false; memory_ = MAP_FAILED; }
    return ok;
  }
 private:
  vfio_region_info region(unsigned index) const {
    vfio_region_info r{}; r.argsz = sizeof(r); r.index = index;
    syscheck(ioctl(device_, VFIO_DEVICE_GET_REGION_INFO, &r) == 0, "VFIO_DEVICE_GET_REGION_INFO");
    require(r.offset <= uint64_t(std::numeric_limits<off_t>::max()) && r.size <= uint64_t(std::numeric_limits<off_t>::max()) - r.offset, "invalid VFIO region bounds");
    return r;
  }
  int container_ = -1, group_ = -1, device_ = -1;
  vfio_region_info bar_{};
  void *memory_ = MAP_FAILED;
  bool mapped_ = false;
  static constexpr size_t bytes_ = 65536;
  static constexpr uint64_t iova_ = 0x10000000;
};
void selftest() {
  require(valid_bdf("0000:c0:00.0") && valid_bdf("0000:ff:1f.7"), "valid BDF rejected");
  for (const auto *s : {"../evil", "0000:c0:20.0", "0000:c0:00.8", "0000:c0:00.00"})
    require(!valid_bdf(s), "invalid BDF accepted");
  require(register_access(0x4000, 0x28, 4) && register_access(0x4000, 0x1ffc, 4), "BAR false negative");
  require(!register_access(0x4000, 0x2000, 4) && !register_access(0x4000, 0x29, 4) &&
          !register_access(0x20, 0x20, 4) && !register_access(0x4000, UINT32_MAX, 4), "BAR range bypass");
  const uint8_t id[] = {0x86,0x80,0x25,0x27}; require(le(id,4) == 0x27258086, "PCI endian decode");
  char tmp[] = "/tmp/neko-vfio-test-XXXXXX"; syscheck(mkdtemp(tmp) != nullptr, "mkdtemp");
  const fs::path root(tmp); struct Cleanup { fs::path p; ~Cleanup() { std::error_code ec; fs::remove_all(p,ec); } } cleanup{root};
  const std::string bdf = "0000:c0:00.0"; const auto d = root / "pci" / bdf; const auto g = root / "15";
  fs::create_directories(d); fs::create_directories(g / "devices"); fs::create_directory(root / "vfio-pci");
  std::ofstream(d / "vendor") << "0x8086\n"; std::ofstream(d / "device") << "0x2725\n";
  std::ofstream(d / "reset_method") << "flr\n";
  fs::create_symlink(root / "vfio-pci", d / "driver"); fs::create_symlink(g, d / "iommu_group");
  fs::create_symlink(d, g / "devices" / bdf);
  require(preflight(root / "pci", bdf) == "15", "isolated fixture rejected");
  auto rejects = [&] { try { (void)preflight(root / "pci", bdf); } catch (const std::exception &) { return true; } return false; };
  fs::create_symlink(d, g / "devices" / "0000:c0:00.1"); require(rejects(), "shared group accepted");
  fs::remove(g / "devices" / "0000:c0:00.1");
  std::ofstream(d / "reset_method") << "flr bus\n"; require(rejects(), "bus fallback accepted");
  std::ofstream(d / "reset_method") << "flr\n";
  std::ofstream(d / "device") << "0x1234\n"; require(rejects(), "foreign device accepted");
  std::cout << "VFIO offline selftest PASS\n";
}
} // namespace
int main(int argc, char **argv) {
  try {
    if (argc == 2 && std::string_view(argv[1]) == "--self-test") { selftest(); return 0; }
    if (argc != 3 || std::string_view(argv[1]) != "--probe") {
      std::cerr << "usage: neko_vfio_probe --self-test | --probe <already VFIO-bound AX210 BDF>\n"; return 2;
    }
    Session s; s.open(argv[2]);
    const auto rev = s.read32(0x28); // IWX_CSR_HW_REV, read-only
    require(rev && rev != UINT32_MAX, "invalid Intel hardware revision");
    std::cout << "CSR_HW_REV=0x" << std::hex << rev << std::dec << "\n";
    s.map_dma(); require(s.release(), "VFIO cleanup failed");
    std::cout << "VFIO smoke PASS (no firmware, no TX, no bus mastering enabled)\n";
    return 0;
  } catch (const std::exception &e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
