// SPDX-License-Identifier: GPL-2.0-only
#include "iwx.h"
#include "plat.h"
#include "awdl_link_wire.h"
#include <climits>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {
constexpr const char *default_dir = "build-linux-p0/firmware";
bool check_firmware(const std::string &dir, std::string &error) {
  const auto card = cards::select(0x2725, 0x420, 0x0010d000, 0x00248086);
  if (!card.known || card.firmware != "iwlwifi-ty-a0-gf-a0-68.ucode" ||
      card.pnvm != "iwlwifi-ty-a0-gf-a0.pnvm") {
    error = "unexpected AX210 card selection"; return false;
  }
  Firmware fw;
  if (!fw.load(dir + "/" + card.firmware, error)) return false;
  std::vector<uint8_t> pnvm;
  if (!plat_read_file(dir + "/" + card.pnvm, pnvm, error)) return false;
  if (fw.raw.empty() || fw.regular.empty() || !fw.iml || !fw.iml_len || pnvm.empty()) {
    error = "incomplete runtime image, IML or PNVM"; return false;
  }
  std::cout << "AX210 firmware " << fw.version << ": " << fw.raw.size()
            << " bytes, runtime TLVs=" << fw.regular.size()
            << ", IML=" << fw.iml_len << ", PNVM=" << pnvm.size() << "\n";
  return true;
}
}
int main(int argc, char **argv) {
  const auto log = [](const std::string &s) { std::cout << s << std::endl; };
  std::string error;
  if (argc == 2 && std::string_view(argv[1]) == "--self-test") {
    IwxDevice d(log);
    IwxDevice::Options opt;
    // This calls the original open() against the fail-closed Linux adapter.
    if (d.open(opt,error) || d.healthy() || !d.stop()) return 1;
    if (d.prepare_linux("invalid",default_dir,error) ||
        d.prepare_linux("invalid",default_dir,error,LinuxProbeMode::Boot) ||
        d.prepare_linux("invalid",default_dir,error,LinuxProbeMode::Init) ||
        d.prepare_linux("invalid",default_dir,error,LinuxProbeMode::RadioRx) ||
        d.prepare_linux("invalid",default_dir,error,LinuxProbeMode::RadioTx) ||
        d.prepare_linux("invalid",default_dir,error,LinuxProbeMode::AwdlLink) ||
        d.prepare_linux("invalid",default_dir,error,static_cast<LinuxProbeMode>(99))) return 1;
    if (check_firmware("/dev/null",error)) return 1;
    std::cout << "IwxDevice core link and fail-closed checks PASS\n";
    return 0;
  }
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--firmware-check") {
    if (check_firmware(argc == 3 ? argv[2] : default_dir,error)) {
      std::cout << "Upstream firmware parser PASS (no hardware access)\n";
      return 0;
    }
  } else if (argc == 3 && linux_probe_mode(argv[1])) {
    const auto mode = *linux_probe_mode(argv[1]);
    int link_fd=-1;
    if (mode==LinuxProbeMode::AwdlLink) {
      const char *s=std::getenv("NEKO_RADIO_FD");
      char *end=nullptr; errno=0;
      const long n=s?std::strtol(s,&end,10):-1;
      if (!s || errno || !end || *end || n<3 || n>INT_MAX || !neko_link_valid_fd(static_cast<int>(n))) {
        std::cerr << "Use linux/run-awdl.py for an inherited AWDL socket\n"; return 2;
      }
      link_fd=static_cast<int>(n);
    }
    // Verify the files before opening the explicitly bound card.
    if (check_firmware(default_dir,error)) {
      IwxDevice d(log);
      if (d.prepare_linux(argv[2],default_dir,error,mode,link_fd)) {
        if (mode == LinuxProbeMode::AwdlLink)
          std::cout << "Intel AWDL action link probe PASS (peer status separate)\n";
        else if (mode == LinuxProbeMode::RadioTx)
          std::cout << "Intel radio TX/RX probe PASS (test hotspot response verified)\n";
        else if (mode == LinuxProbeMode::RadioRx)
          std::cout << "Intel radio RX probe PASS (no host TX submitted)\n";
        else if (mode == LinuxProbeMode::Init)
          std::cout << "Intel firmware INIT/NVM probe PASS (no monitor/STA/TX started)\n";
        else if (mode == LinuxProbeMode::Boot)
          std::cout << "Intel firmware ALIVE probe PASS (no monitor/STA/TX started)\n";
        else
          std::cout << "Intel upstream ring preparation PASS (no BME, firmware boot or TX)\n";
        return 0;
      }
    }
  } else {
    std::cerr << "usage: neko_iwx_prepare --self-test | --firmware-check [dir] | --probe BDF | --boot BDF | --init BDF | --radio-rx BDF | --radio-tx BDF | --awdl-link BDF\n";
    return 2;
  }
  std::cerr << "FAIL: " << error << '\n'; return 1;
}
