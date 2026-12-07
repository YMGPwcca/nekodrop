// SPDX-License-Identifier: GPL-2.0-only
#include "proxy.h"
#include "dma.h"
#include "iova_arena.h"
#include "vfio_transport.h"
#include <array>
#include <iostream>
#include <string_view>

using neko::vfio::require;
using neko::vfio::IovaArena;
namespace {
void selftest() {
  alignas(4096) std::array<uint8_t, 8 * 4096> mem{};
  mem.fill(0xa5);
  IovaArena a;
  require(!a.init(mem.data()+1, 0x10000000, 8), "unaligned arena accepted");
  require(!a.init(mem.data(), UINT64_MAX-4095, 8), "IOVA overflow accepted");
  require(a.init(mem.data(), 0x10000000, 8), "valid arena rejected");
  require(!a.fits({7,2}) && !a.fits({0}), "overcommit accepted");
  require(a.reserve_runs({3,2,1,1,1}) && !a.reserve_runs({1}), "reservations failed");
  auto p = a.alloc(32, 16), q = a.alloc(64, 64);
  require(p && q && q.pa == p.pa+64 && p.va[0]==0 && q.va[63]==0, "small allocations");
  auto b = a.alloc(8192,4096), c = a.alloc(12288,4096);
  require(b && c && c.pa==0x10000000 && b.pa==c.pa+12288, "reserved large allocations");
  require(a.alloc_page() && a.alloc_page() && !a.alloc_page(), "arena capacity");
  require(a.used()==8 && !a.alloc(1,3) && !a.alloc(SIZE_MAX), "allocation checks");
  a.trim(); require(!a.alloc(1) && !a.fits({1}), "trim must seal allocation");
  RegProxy proxy; DmaPool pool; std::string error;
  require(!proxy.open(error) && !pool.attach(proxy,error) && !pool.init(8192,8192,error), "implicit hardware access");
  require(!proxy.open_bdf("invalid",error) && !proxy.is_open(), "invalid BDF opened");
  proxy.write32(0,0); require(proxy.failed(), "write not fail-closed");
  require(!proxy.set_close_ops({{0,0,1}}), "DMA start guard missing");
  std::cout << "VFIO adapter / IOVA allocator selftest PASS\n";
}
void probe(const std::string &bdf) {
  DmaPool pool; RegProxy proxy; std::string error;
  require(proxy.open_bdf(bdf,error), error);
  require(proxy.vendor()==0x8086 && proxy.device()==0x2725 && proxy.bar_len()==16384, "incorrect PCI identity");
  std::vector<RegOp> reads{{0x28,0,0},{0x28,0,0}};
  require(proxy.batch(reads) && reads[0].value && reads[0].value!=UINT32_MAX && reads[0].value==reads[1].value, "CSR read failed");
  std::cout << "CSR_HW_REV=0x" << std::hex << reads[0].value << " subsystem=0x" << proxy.subsystem_id() << std::dec << '\n';
  if (!pool.attach(proxy,error) || !pool.init(8192,8192,error)) throw std::runtime_error(error);
  require(pool.reserve_runs({8,16,64}), "ring reservations failed");
  auto x=pool.alloc(32768,4096), y=pool.alloc(65536,4096), z=pool.alloc(262144,4096);
  require(x && y && z && y.pa==x.pa+32768 && z.pa==y.pa+65536, "ring allocation failed");
  for (size_t i=0;i<2048;++i) require(bool(pool.alloc_page()), "RX/TX page allocation failed");
  std::cout << "DMA allocator: " << pool.pages_used() << "/" << pool.pages_locked() << " pages used (CPU-only test)\n";
  pool.trim(); require(!pool.alloc_page(), "trim allocation guard failed");
  require(proxy.close_linux(), "VFIO cleanup failed");
  require(!pool.alloc_page() && !pool.pages_locked(), "stale mapping accessible");
  std::cout << "VFIO adapter smoke PASS (no BME, firmware or TX)\n";
}
}
int main(int argc,char **argv) {
  try {
    if (argc==2 && std::string_view(argv[1])=="--self-test") selftest();
    else if (argc==3 && std::string_view(argv[1])=="--probe") probe(argv[2]);
    else { std::cerr << "usage: neko_vfio_adapter_probe --self-test | --probe <BDF>\n"; return 2; }
    return 0;
  } catch(const std::exception &e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
