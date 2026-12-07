// SPDX-License-Identifier: GPL-2.0-only
// P1a transport regression test.
#include "vfio_transport.h"

using namespace neko::vfio;
namespace {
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
    s.map_dma(65536); require(s.release(), "VFIO cleanup failed");
    std::cout << "VFIO smoke PASS (no firmware, no TX, no bus mastering enabled)\n";
    return 0;
  } catch (const std::exception &e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
