# NekoDrop Linux experiment: P0

This is an **offline platform and crypto port**, not an installable AirDrop
application. It leaves the existing Windows target and driver paths unchanged.
It deliberately does not claim PCI ownership, access MMIO, program DMA, load
firmware into a device, or modify network interfaces. No real radio has been
validated. No firmware files are bundled.

## Build and test (Arch/CachyOS)

    sudo pacman -S --needed base-devel cmake pkgconf nettle python
    cmake -S linux -B build-linux-p0 -DCMAKE_BUILD_TYPE=Release
    cmake --build build-linux-p0 -j
    ctest --test-dir build-linux-p0 --output-on-failure
    python3 linux/doctor.py

Debian dependencies: `build-essential cmake pkg-config nettle-dev python3`.
The P0 target uses GNU Nettle (GPL-2-or-later option, avoiding the OpenSSL 3
license conflict with the GPL-2-only sources), and Linux getrandom. It
implements the existing plat.h and crypto.h interfaces and exercises known
vectors plus negative cases. It does not build the Intel firmware loader,
station state machine, radio daemon, or Windows app yet.

## Architecture and remaining work

- P0: portable timer, firmware-file IO, barriers, formatting, WPA crypto;
  read-only Intel PCI and IOMMU group inventory. Linux test target only.
- P1: audit actual Intel IDs and register/firmware ABI, then implement
  RegProxy + DmaPool over a real IOMMU-backed VFIO device. Use a dedicated
  test machine with an alternate network connection and explicitly selected
  PCI BDF; require isolated group, DMA isolation, correct BAR limits, reset
  support and safe shutdown. Never infer DMA addresses from pagemap or
  fall back to no-IOMMU mode. Validate crash cleanup before real TX.
- P2: port the radio_link control/data transport (Unix-domain socket then
  shared memory/eventfd), station Ethernet TAP and AWDL IPv6 TUN, and
  Linux service supervision. Port or adapt the AWDL and AirDrop engines;
  preserve regulatory constraints and protect local IPC.
- P3: physical testing: firmware startup, RX/TX in both directions, then
  concurrent STA + AWDL, DHCP, WPA2/WPA3, throughput and restoration after
  process crash, suspend and reboot. Do not enable automatic driver takeover
  until the recovery tests are demonstrably reliable.

P0 builds against the existing two upstream interface headers. It is not
proof that the rest of the Windows source compiles on Linux. The PCI doctor
reports candidate hardware and group membership; it does not decide support.
