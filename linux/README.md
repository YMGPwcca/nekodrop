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

## P1a: AX210 VFIO hardware transport smoke test

This experimental test is restricted to PCI ID 8086:2725, a singleton IOMMU
group and FLR-only reset. It requires the legacy VFIO type1v2 container API,
coherent DMA and 4 KiB host/IOMMU pages. It checks PCI identity, disabled bus
mastering, BAR0/IRQ metadata and the Intel CSR_HW_REV register, then maps and
unmaps a 64 KiB DMA arena at a fixed test IOVA. It does not program registers,
enable bus mastering, load firmware, exercise device DMA or transmit frames.
The offline fixture tests input and bounds checks, not actual VFIO ioctls.

Build with the commands above; CTest includes the new linux_vfio_fixture.
Run hardware tests only from a local terminal on a test machine, preferably
with Ethernet or USB tethering. The helper temporarily disconnects Wi-Fi
and binds only the explicitly chosen AX210 to vfio-pci. It attempts to
restore iwlwifi, driver_override and reset_method on normal exit, failure,
INT, TERM or HUP. Hard kills, hangs and power loss are not covered; be ready
to reboot locally. Nothing is written to boot configuration. Do not run over
an SSH connection using the tested interface.

    sudo bash linux/vfio-smoke.sh --accept-wifi-disconnect 0000:c0:00.0 ./build-linux-p0/neko_vfio_probe

Replace the BDF with the actual AX210 PCI address. The probe by itself
refuses any device not already bound to vfio-pci and does not bind drivers.
No no-IOMMU fallback, unsafe VFIO options, bus reset, or permanent driver
override is permitted. If the legacy API is unavailable, stop and evaluate
iommufd/cdev instead. Real hardware success and restoration are still untested.
