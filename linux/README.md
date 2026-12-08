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

## P1b: RegProxy and DmaPool adapters

The Linux target now builds the existing upstream RegProxy and DmaPool APIs
against a shared VFIO session. RegProxy requires an explicit BDF and rejects
all register writes and nonempty close-ops; firmware startup is not enabled.
DmaPool uses an IOMMU-contiguous IOVA arena rather than host physical page
numbers. Allocations are aligned, zeroed and bounded, with multi-page
reservations and a 64 MiB cap. Growth is unsupported; trim seals the arena
and keeps the mapping pinned until the device is closed. The existing Windows
implementation is unchanged. The complete Intel radio is not linked yet.

After building and passing all four offline tests, use the same local-console
helper with the new probe (temporarily disconnects Wi-Fi):

    sudo bash linux/vfio-smoke.sh --accept-wifi-disconnect 0000:c0:00.0 ./build-linux-p0/neko_vfio_adapter_probe

This exercises the actual adapter APIs, checks the subsystem ID, maps 32 MiB,
allocates multi-page ring-shaped buffers and 2048 pages, then closes the device
before releasing DMA memory. It tests CPU access and mapping only, not actual
device DMA or firmware. If mapping fails due to memlock, report the error;
do not disable IOMMU or use unsafe VFIO options.

For subsequent AX210 firmware bring-up, prepare the exact API 68 ucode and PNVM
from the pinned ForbiddenItlwm dependency (no system firmware changes):

    bash linux/prepare-ax210-firmware.sh

The script checks both Git blob IDs and refuses to overwrite mismatching files.
The files are stored only under the build directory by default. It requires
curl and git; it has not downloaded or loaded firmware on any test device yet.

## P2a: compile the Intel core and prepare real upstream rings

Opt in to the new target (the P0/P1 targets still work without this option):

    cmake -S linux -B build-linux-p0 -DCMAKE_BUILD_TYPE=Release -DNEKO_BUILD_IWX_CORE=ON
    cmake --build build-linux-p0 -j
    ctest --test-dir build-linux-p0 --output-on-failure
    ./build-linux-p0/neko_iwx_prepare --firmware-check

This compiles iwx.cpp, iwx_sta.cpp, iwx_scan.cpp, fw.cpp, rx_reorder.cpp and
wpa3.cpp, runs the existing upstream offline tests, and parses the pinned
firmware via the actual upstream parser. The core is not a runnable radio
daemon yet. The optional next test exercises the upstream identify() and
alloc_rings() methods with a real isolated AX210 VFIO device. From the
repository root, local console only, after all tests and firmware-check pass:

    sudo bash linux/vfio-smoke.sh --accept-wifi-disconnect 0000:c0:00.0 ./build-linux-p0/neko_iwx_prepare

The probe checks the pinned firmware, reads hardware IDs, maps a bounded
64 MiB IOVA arena and prepares the actual command/RX/AWDL/STA TX descriptors.
PCI bus mastering stays disabled and RegProxy still rejects all MMIO writes.
No firmware is started; no radio frames are sent or received. The complete
core build and the physical ring preparation require validation on the
target system. If any stage fails, collect the exact compiler/probe output
and do not attempt a firmware boot until the failure is resolved.

## P2b: experimental AX210 firmware ALIVE/PNVM

The previous P0/P1/P2a probes remain read-only. The new active test is explicit,
restricted to the same isolated AX210 VFIO function with FLR-only reset,
coherent DMA, and the verified MSI-X geometry. It uses the real upstream
start_hw() and load_firmware() code. A successful test consumes the firmware's
ALIVE notification through RX DMA and, when the firmware reports a SKU, its
PNVM_INIT_COMPLETE notification. It does not run the remaining INIT sequence,
create a monitor or station, associate to an AP, or intentionally transmit
radio frames.

Build with NEKO_BUILD_IWX_CORE=ON, run all eight tests, and verify the pinned
firmware with prepare-ax210-firmware.sh and neko_iwx_prepare --firmware-check.
Run from a local console only, on an idle machine with an alternate network
connection and no suspend during the test:

    sudo bash linux/vfio-smoke.sh --accept-firmware-boot 0000:c0:00.0 ./build-linux-p0/neko_iwx_prepare

Unlike P2a this enables PCI bus mastering and device DMA. Writes are gated
until a DMA arena is mapped and a VFIO reset has succeeded. Only the expected
AX210 stop contract arms BME; the MSI-X vector table and PBA remain excluded.
The wrapper limits runtime (45s plus 5s kill grace), and the normal path stops
the radio, clears BME, and resets via VFIO before unmapping. On exit the
wrapper also requests sysfs FLR before rebind; if this fails it leaves the
card with VFIO instead of automatically handing it to iwlwifi. Reboot locally
if recovery fails or the machine hangs. SIGKILL, kernel faults and power loss
are not covered by a userspace guarantee: crash cleanup relies on VFIO and
the IOMMU. No persistent driver configuration is installed.

Hardware result for commit 25c6aff: on CachyOS, AX210 8086:2725 subsystem
8086:0024, the operator observed all eight offline tests passing, successful
ALIVE via RX DMA, 13804 bytes of SKU-specific PNVM and PNVM_INIT_COMPLETE,
followed by final VFIO FLR, recovery FLR and iwlwifi rebind. This is one
successful hardware run, not a general hardware safety proof.

## P2c: firmware INIT and NVM (explicit opt-in)

Run the existing build with NEKO_BUILD_IWX_CORE=ON, all nine offline tests
and the firmware parser check before proceeding. Use the same pinned
firmware and local-console safety precautions as P2b. The new mode keeps
all VFIO/FLR and IOMMU requirements unchanged:

    sudo bash linux/vfio-smoke.sh --accept-firmware-init 0000:c0:00.0 ./build-linux-p0/neko_iwx_prepare

After successful ALIVE and PNVM, the original run_init_sequence() sends
INIT_EXTENDED_CFG and NVM_ACCESS_COMPLETE, waits for INIT_COMPLETE, reads
NVM_GET_INFO, and performs the upstream antenna, Bluetooth coexistence, SoC,
DQA, power and current regulatory-domain commands. It does not start a
monitor, station, active scan, or send user frames. Linux rejects firmware
command failures even when no response payload is requested. The probe
requires valid antenna masks, a nonzero unicast MAC, a drained command ring,
and a one-second idle health check before normal stop and mandatory FLR.
The upstream NVM log includes the card's MAC; redact it when sharing logs
if desired. The entire mapped arena stays pinned until VFIO close.

P2c result for commit 817cbe0 on the target AX210: nine offline tests passed,
INIT_COMPLETE received, eight commands completed with zero pending, TX/RX
antenna masks 0x3, LAR on, domain 00, idle health and both FLRs passed.
The reported MAC ended in 00:00; P3a corrects the CSR MAC decode. This
does not yet establish AirDrop or concurrent internet connectivity.

## P3a: over-air listener RX

Build with NEKO_BUILD_IWX_CORE=ON and pass all ten offline tests, then
verify the pinned firmware. Use a local terminal and alternate internet
connection; this test disconnects Wi-Fi and starts the Intel firmware.

    sudo bash linux/vfio-smoke.sh --accept-radio-rx 0000:c0:00.0 ./build-linux-p0/neko_iwx_prepare

The probe reuses the full upstream INIT path, then starts the real listener
PHY/MAC/binding/monitor station and queue on permitted 2.4 GHz channels
(6, 1, 11, 20 MHz) for four seconds each. Both VALID and ACTIVE firmware
flags are required; no regulatory override is made. It counts CRC-validated
frames and broadcast beacons only, retains no capture or SSIDs/addresses,
and requires a beacon to declare success. A quiet channel is inconclusive,
not proof of broken hardware. A nearby test AP on an allowed channel is
recommended. The application submits no frame TX, active scan or association;
the firmware's automatic radio behavior has not been independently measured.
The same timeout, stop, FLR and rollback procedure as P2b/P2c applies.

For Linux AX210 the CSR MAC decode now takes the final two bytes from the
low half of the second register, consistent with Linux iwlwifi
(iwl_flip_hw_address in iwl-nvm-parse.c). Windows behavior is unchanged.
Compare the NVM MAC locally with ethtool -P wlan0 before running the test;
the actual permanent address need not be shared. Hardware result for commit 9b07122: 10/10 offline tests passed on the
target CachyOS AX210, followed by 2291 frames and 618 beacons across
channels 6, 1 and 11, zero host TX submissions, and successful VFIO FLR
and iwlwifi rebind. The corrected MAC no longer ends in 00:00; comparison
with the kernel permanent MAC is still pending (wlan0 was not present).

## P3b: bounded over-air TX/RX test

Create a temporary visible 2.4 GHz hotspot that you own on a separate
phone or AP, named exactly NekoDrop-Test. Keep only one AP with that
SSID nearby; a secured hotspot is fine and no password is needed.
No clients need to associate. This probe does not join the hotspot.

Build with NEKO_BUILD_IWX_CORE=ON, pass all eleven offline tests and
check the pinned firmware. Then run at a local console:

    sudo bash linux/vfio-smoke.sh --accept-radio-tx 0000:c0:00.0 ./build-linux-p0/neko_iwx_prepare

The driver passively visits allowed 2.4 GHz channels (1-13, preferring
6/1/11), at 20 MHz, and sends nothing until it hears the exact test SSID.
It requires both VALID and ACTIVE channel flags and an enabled radio.
It submits at most three normal directed-SSID Probe Requests, one at
a time, using a fresh local unicast address and the upstream TX ring.
Success requires a drained TX queue, successful firmware completions
(including DIRECT_DONE for broadcast), and a Probe Response from the
detected test AP addressed to the fresh listener MAC. A successful
broadcast completion alone is not proof of RF transmission or an ACK.
No association, data frames, or regulatory changes are performed.
Only aggregate counters are printed; no capture is stored. Turn off the
test hotspot afterward. If no hotspot is found, no host TX is submitted.
A missing response is inconclusive about the physical radio; use a
known responsive AP and collect the exact output for diagnosis.

The existing 45-second timeout, VFIO reset, IOMMU isolation, and recovery
FLR/rebind apply. This active hardware test and integrated build have not
yet been validated on the target. Passing it would verify management
frame TX/RX, not yet AWDL, AirDrop, or concurrent Wi-Fi.

P3b result for commit 068fa72: 11/11 offline tests passed; the operator's
test hotspot was found on channel 11; one TX submitted/completed successfully,
one matching Probe Response received, and normal FLR and iwlwifi rebind
completed. This verifies over-air management TX/RX on the target AX210.

## P3c1: real OWL AWDL action exchange over radio_link v3

The radio continues to use the upstream Intel core. OWL is a separate
GPL-3.0-or-later executable, built from the exact OWL commit
da255a70f221784c836d943dd3f243bc798f223b referenced by NekoDrop's pinned
winawdl submodule. A private inherited AF_UNIX SOCK_SEQPACKET socketpair
carries the existing radio_link v3 header and payload (one record per
datagram; no Windows pipe or SHM). The supervisor drops OWL to the invoking
user's UID/GID before executing it. No public listening socket is created.

Build the radio with NEKO_BUILD_IWX_CORE=ON and pass its twelve offline
tests. Then, as a normal user, fetch/build the pinned OWL source and run
its real MIF generator/parser self-test. The preparation script initializes
only the required radiotap submodule (pinned at
94984dd829a605a2d7af55241145c159607f3b30), including on an existing checkout;
no googletest checkout is required:

    bash linux/prepare-owl.sh

At a local terminal with alternate internet, optionally open AirDrop on
a nearby Apple device you own (Everyone for 10 Minutes), and run:

    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0

This test uses channel 6 at 20 MHz only, requires firmware VALID and
ACTIVE flags and an enabled radio, and exchanges the OWL library's real
broadcast PSF/MIF frames for about twenty seconds. Only bounded, correctly
framed AWDL action traffic with the session's source address is allowed.
It does not transmit data frames, enable a TAP, start IPv6 or expose an
AirDrop service. The OWL parser reports valid peer events independently
from radio TX completions. With no Apple peer, a clean transport/TX result
is useful but is not an AWDL discovery pass. No packet capture is saved.

The root supervisor waits for the radio wrapper to restore iwlwifi.
Existing VFIO isolation, timeout, stop, final FLR and recovery FLR apply.
The independent socket/policy fixture was tested with GCC C++20 and
ASan/UBSan; the pinned OWL build and actual radio exchange have not yet
been run on the target. The legacy OWL parser is experimental and is
not security audited. P3c2 will require the full OWL scheduler and Linux
TAP/IPv6 data plane before integrating the AirDrop application.

### P3c1 diagnostic follow-up

The operator's hardware run after 69fd5a1 reported 209 successful action
TX completions, 107 AWDL RX records forwarded with zero socket drops, and
both process exits and recovery FLR successful. OWL rejected all 107 records
and did not validate a peer. This proves the transport is functioning but
does not identify the origin of those frames or establish peer discovery.

The diagnostic build preserves the pinned OWL parser and its RSSI/version
checks, and adds aggregate return codes, signed RSSI range, action header
version/subtype counts and the last TLV type/length before a parser error.
The last TLV is a diagnostic hint, not necessarily the failed TLV (the error
may occur after that callback). No MAC addresses, names, packet payloads
or captures are collected by the new counters. The probe keeps running as
an unprivileged process. No changes to radio firmware, regulatory flags,
or VFIO hardware access are needed.

Rebuild only the OWL executable using linux/prepare-owl.sh, pass both OWL
tests, then repeat linux/run-awdl.py with the nearby device active. Report
the OWL RX diagnostic lines and radio totals. The original aggregate
rejected count is insufficient to distinguish weak RSSI, incompatible
action version, malformed TLVs and other parser results.

### Configurable discovery RSSI

The subsequent run at 7c62014 passed both OWL tests and forwarded 95 AWDL
actions (79 PSF and 16 MIF) at -79 to -69 dBm. All 95 had the expected
0x10 action-header version, and all 95 returned IGNORE_RSSI. This isolates
the first rejection gate; it does not establish that the remaining TLVs
are compatible or identify the transmitting device.

The normal -65 dBm threshold and -5 dB grace remain unchanged by default.
To exercise the observed weak-signal frames in an explicitly requested
diagnostic run, rebuild OWL and use:

    bash linux/prepare-owl.sh
    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --rssi-threshold -85

The CLI accepts -90 through -65 dBm; both launcher and unprivileged OWL
process validate the argument. The lower threshold is session-only and
does not disable RSSI, version, frame format, or regulatory checks. It
can admit more distant peers; it is not a change to production discovery
policy. The synthetic MIF regression test exercises rejection at the
default threshold, acceptance at the requested threshold, invalid version
rejection and the existing peer RSSI grace. Three OWL CTest tests are now
expected. The standalone argument-policy fixture was checked locally
with GCC and ASan/UBSan; full OWL build and over-air discovery still
require the target host. No Intel-core rebuild is needed.

## P3c2: isolated TAP and link-local IPv6 data probe

Hardware result at 0d2eddf with threshold -85 dBm: all 3 OWL tests,
210 successful action TX completions, 126/126 actions parsed, two valid
peer events (not necessarily two unique devices), no socket drops, and
successful recovery FLR/iwlwifi restore. Peer source was not verified
against a specific phone. AWDL discovery is confirmed on the target.

Rebuild the Intel core and the pinned OWL probe:

    cmake -S linux -B build-linux-p0 -DCMAKE_BUILD_TYPE=Release -DNEKO_BUILD_IWX_CORE=ON
    cmake --build build-linux-p0 -j
    ctest --test-dir build-linux-p0 --output-on-failure
    bash linux/prepare-owl.sh

Then on a local terminal, with your own peer ready and an alternate
internet connection:

    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --rssi-threshold -85 --data-probe

The opt-in data mode creates a temporary network namespace and a nonpersistent
awdl0 TAP, MTU 1280, shared locally administered MAC and matching EUI-64
IPv6 link-local address. No IPv4 address, forwarding, default route,
host interface or router advertisement/autoconfiguration is installed.
OWL is unprivileged inside the namespace and uses its existing data
generator and unicast/multicast scheduling helpers. The narrow receive
decoder accepts single-MSDU AWDL IPv6 frames, verifies lengths and addresses
and writes exact-length Ethernet frames to TAP only from known valid peers.
It deliberately does not use the legacy unbounded A-MSDU output parser.
Only ordinary link-local IPv6 and link-local multicast are allowed; no
aggregation, HT-control, channel changes, or additional RF authorization.
Up to 64 data submissions, 16 queued packets, and the existing 20-second
session duration bound the trial. Action-only mode is still the default.

The launcher sends three ICMPv6 echo requests to ff02::1 on the isolated
AWDL link; specify --peer-ip with your own known link-local peer address
for unicast instead. Multicast loopback is disabled, and both RF TX and
RX-to-TAP counters must be nonzero for the complete test to pass. Some
devices do not reply to multicast echo. Missing
echo is inconclusive, not proof of a broken radio. Look for separate
P3c2 TAP host TX, AWDL TX, TAP RX, and kernel echo round-trip results.
A radio completion alone is not proof of delivery. No packet capture,
AirDrop service or file transfer is enabled. The data path is an early
fixed-channel implementation, not the complete NekoDrop data plane.

Requires Python 3.12+, iproute2, iputils ping, sysctl and /dev/net/tun.
The namespace is removed on normal/error/interrupt cleanup; SIGKILL
or kernel failure can leave a namespace behind. Inspect ip netns list
and remove only the printed temporary namespace after the process exits.
The shared frame-policy fixture passed local C/C++ GCC and ASan/UBSan,
and EUI-64/Python syntax checks passed. The full build, Linux TAP creation,
and RF IPv6 exchange have not yet been tested on target hardware.

### P3c2 follow-up: explicit echo binding and packet metadata

The operator passed 12/12 Intel and 5/5 OWL tests at 4f74f66. The first
run forwarded five RF IPv6 RX frames but dropped all at the valid-peer
gate. The second submitted seven IPv6 frames and injected two received
IPv6 frames into TAP. Neither run produced an ICMPv6 Echo Reply; both
restored iwlwifi and removed the namespace. iputils reported source ::
in its banner, although the existing IPv6 gate only passes link-local
sources, so that banner alone does not establish a wrong over-air source.

The follow-up replaces iputils ping with a bounded ICMPv6 raw-socket
helper in the existing isolated namespace. It explicitly binds the
assigned link-local source and awdl0, disables multicast loopback, and
requires a remote link-local Echo Reply matching a random session nonce,
ID, outstanding sequence number, receiving interface and destination.
It sends at most three echo requests. A non-echo or unrelated IPv6
packet cannot count as a successful echo round-trip. The raw socket
requires CAP_NET_RAW (already present when launched via sudo on the
target); it does not add capabilities to the unprivileged OWL process.

OWL now reports packet types at host TX, RF submission, RF RX, peer
gate drop and TAP RX, separately counts missing versus not-yet-valid
peers, and counts any host source that differs from the TAP EUI-64.
The multicast scheduler requires currently valid peers rather than
historical discovery events. OWL's existing peer TTL, RSSI, regulatory,
radio and frame validation policies remain unchanged.

Rebuild OWL only (seven tests expected):

    bash linux/prepare-owl.sh
    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --rssi-threshold -85 --data-probe

Optionally provide --peer-ip with the known link-local address of your
own test device to avoid relying on multicast echo responses. Peer
devices can ignore echo; that does not preclude DNS-SD or AirDrop.
The C metadata fixture passed GCC Release and ASan/UBSan; Python nonce
matching and syntax tests passed locally. The container lacks CAP_NET_RAW
and CAP_NET_ADMIN, so the actual socket and TAP path must be verified on
the target. No Intel-core rebuild is required. The probe is still fixed
to channel 6, single-MSDU IPv6 and a 20-second session.

### P3c2 AirDrop DNS-SD probe

At d038ae6 all seven OWL tests passed. The source-bound echo helper sent
three requests and OWL submitted all three; no matching Echo Reply
arrived. One inbound mDNS frame was received from a known but not yet
valid AWDL peer and was dropped. Host-source mismatches were zero.
Do not infer lack of AirDrop support from multicast echo failure.

A small receive queue now holds up to eight eligible direct UDP/5353
mDNS Ethernet frames from known, incomplete peers for at most two seconds.
Only the already-filtered local IPv6 unicast or ff02::fb destination is
eligible. The queue rechecks current peer validity and freshness before
writing to TAP, retains on temporary backpressure, and discards on expiry
or peer disappearance. Frames from unknown peers are still dropped.
OWL peer validity is a protocol readiness check, not cryptographic
authentication. This does not loosen RSSI, RF, IPv6 or peer checks.
The separate counters distinguish held/released/expired/missing/full
from immediate peer-gate drops.

Run the application-layer discovery probe instead of echo:

    bash linux/prepare-owl.sh
    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --rssi-threshold -85 --mdns-probe

The new option implies data-probe mode. After the existing startup
delay, an unprivileged UDP socket inside the isolated namespace joins
ff02::fb on awdl0, sends at most three PTR queries for
_airdrop._tcp.local with explicit source/interface selection, and
looks for remote live PTR records for the exact service. No service is
advertised and no peer name, address or payload is printed or persisted.
A service observation is not necessarily a direct answer to our query,
proof of a specific phone, or a verified file transfer. Action-only and
echo tests remain available unchanged in intent.

Nine OWL CTest tests are expected; no Intel-core rebuild is needed.
The standalone deferred-queue fixture passed GCC Release and ASan/UBSan,
and bounded DNS parser fixtures and Python syntax checks passed locally.
Actual TAP/socket/radio integration remains to be validated on CachyOS.
This is still fixed channel 6, 20 seconds, single-MSDU and bounded TX,
not the production AirDrop engine.

## P3c3a: discovery-only AirDrop receiver

At 6c5673f the operator passed all nine OWL tests, submitted all eleven
host IPv6 frames (including three mDNS queries), delivered five remote
mDNS packets into the unprivileged UDP application, and had zero peer
or socket drops. No matching AirDrop PTR was observed. This establishes
the bidirectional link-local data path, not a correlated remote answer
or the identity of the phone. A sender looking for a receiver need not
advertise a receiver service. Multicast echo is no longer a prerequisite
for attempting application-layer discovery.

Fetch the pinned winawdl AirDrop engine (the same 0db7031 commit used
by NekoDrop upstream) as a regular user:

    bash linux/prepare-airdrop.sh

The script verifies the clean checkout, then uses the real upstream
DNS-SD record builder, TLS context and Discover identity plist in a
loopback fixture. No Windows-specific netif functions are called.
OpenSSL is required; no additional Python package is needed.

Then, at a local console, with your own phone scanning for a recipient:

    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --rssi-threshold -85 --discover-probe

The opt-in process runs unprivileged in the isolated AWDL namespace.
It advertises NekoDrop-Linux using the upstream _airdrop._tcp.local
PTR/SRV/TXT/AAAA/NSEC record set, a fresh random service ID, 15-second
TTL, and flags=1019. It listens for bounded mDNS questions and can
answer multicast or QU unicast requests, using the explicit link-local
source/interface. A fresh self-signed TLS certificate exists only in
a temporary directory; the HTTPS server binds the assigned AWDL
address and port 8771, limits concurrency and requests, and serves only
POST /Discover using the upstream identity plist. /Ask, /Upload and
other POSTs are refused. No sender metadata is parsed or persisted,
no file is accepted, no Apple identity or contacts-only authorization
is attempted. The test ends within the existing bounded radio session;
it sends a goodbye and restores iwlwifi as before.

A discovery pass requires a remote /Discover request to be served,
successful radio/OWL exits and namespace cleanup. An mDNS query alone
does not establish that a phone displays the laptop; /Discover response
submission is not yet a file-transfer pass. There is no BLE beacon in
this initial integration. It remains channel 6 only, 20-second OWL
session, MTU 1280 and the existing data and action budgets.
The wrapper was syntax checked and its real IPv6 loopback TCP/TLS
fixture passed locally with test doubles for the upstream engine APIs.
Direct GitHub clone was unavailable in the container, so the actual
pinned engine fixture and over-air discovery must be checked on target.
No Intel or OWL rebuild is required for this Python-only addition.

### P3c3a follow-up: BlueZ wake beacon and readiness-aligned discovery

At 47e3f9e the real pinned winawdl loopback fixture passed on CachyOS.
The first over-air receiver trial submitted eight mDNS frames, parsed
100 AWDL actions, and completed all 219 firmware TX submissions. A
single inbound mDNS frame was held for an incomplete peer and expired;
there were no inbound HTTPS connections. The result does not establish
whether the sender received our announcements or whether the phone was
one of the observed AWDL peers.

Discovery-only mode now starts the HTTPS/mDNS helper after the radio
has accepted the OWL control handshake, signaled by a private inherited
pipe. The OWL session is 60 seconds, the application advertises for 50
seconds, and the radio deadline is 70 seconds (90-second wrapper timeout).
The extended budgets are 900 action and 256 data submissions, retaining
the existing rate limit and frame/regulatory/peer gates. All other
probe modes retain their original 20-second session and budgets.
No changes to the channel plan or firmware, no file transfers.

An optional --ble-beacon uses BlueZ LEAdvertisement1 and
LEAdvertisingManager1 through D-Bus. It uses the same anonymous
AirDrop wake manufacturer payload as upstream installer/airdrop-beacon.ps1
(Apple company ID, type 5, random contact-hash fields, no real identity).
It does not pair, scan, collect contact information, change adapter power,
or alter existing advertisement instances. The separate regular-user
helper registers a broadcast advertisement with a bounded 55-second
lifetime and unregisters on normal/signal exit; D-Bus disconnect also
removes the registration. No privileged HCI commands are used.
This beacon is used by upstream to wake devices visible to everyone;
whether a Samsung sender reacts to it is unverified.

On Arch/CachyOS, install the optional dependencies if needed:

    sudo pacman -S --needed bluez bluez-utils python-dbus python-gobject

Make sure the selected Bluetooth adapter is powered on and bluetoothd
is running. Run the read-only preflight as your regular user:

    python3 -I -B linux/awdl_ble.py --check --adapter hci0

Rebuild both Intel and OWL, then prepare the pinned AirDrop engine.
Fourteen Intel/platform tests and nine OWL tests are expected.

    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --rssi-threshold -85 --discover-probe --ble-beacon --ble-adapter hci0

Watch for BLE registration and refresh Quick Share with Apple devices
enabled on the operator's phone. Use --discover-probe alone to compare
the same longer session without BLE. Registration is not proof of
over-air reception or device visibility. The BLE fixture verifies payload
and adapter selection policy without touching hardware. The session
policy and pipe fixture passed C/C++ Release and ASan/UBSan locally.
BlueZ D-Bus and full integrated build remain untested in the container.
The phone must still make a remote /Discover request for the application
test to pass. Existing VFIO FLR and namespace cleanup protections apply.

### P3c3a: coexistence and fixed-channel discovery comparison

At 945c249, all 14 Linux and 9 OWL tests plus the actual pinned engine
loopback test passed. BlueZ successfully registered and stopped its
advertisement. Over the 60-second trial, 325 actions were parsed, 34
IPv6 frames were submitted (26 mDNS), 11 inbound mDNS packets reached
TAP, and 661/661 firmware TX completions succeeded. There were eight
remote DNS query packets, none for our AirDrop service, and no HTTPS
connections. Four deferred mDNS frames were released and three expired.
Peer identity and receipt of our announcements remain unconfirmed.

The upstream Intel INIT code notes that Wi-Fi-first Bluetooth
coexistence mode 3 can starve BLE on some cards; mode 1 helped an AX200.
The launcher now allows --bt-coex 1, 2 or 3 and still defaults to 3.
Use mode 1 for the next controlled comparison. Radio/OWL count
advertised peer channel slots and whether multicast TX had a currently
valid peer with an overlapping channel schedule. These are aggregate
observations, not a claim that a peer actually received the frame.

    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --rssi-threshold -85 --discover-probe --ble-beacon --bt-coex 1

An explicit --channel 44 or --channel 149 may also be tried in
discovery mode. Each is a separate fixed 20 MHz session; no live
cross-band switching. The firmware must report VALID and ACTIVE.
If the requested valid 5 GHz channel is passive, request a bounded
passive UMAC scan and process only the firmware's own regulatory
notifications. Do not override the country or assume a received beacon
authorizes transmission. If firmware still reports passive, refuse
AWDL TX and restore iwlwifi. Later regulatory notices are honored
during the session. No fallback to a different channel is hidden.

The original channel 6 remains the default. The 5 GHz path is
experimental and its scan/init behavior has not been hardware-tested.
Both Intel and OWL need rebuilding; expect 15 Linux and 9 OWL tests.
The new standalone selection/regulatory policy fixture passed C/C++
Release and ASan/UBSan locally. Full builds, passive scanning and
over-air behavior remain to be verified on the operator's AX210.

### P3c3a: peer-specific timing and rendezvous

At 9bd962e the operator passed all 15 Linux and 9 OWL tests. Channel 6
received six live AirDrop PTR packets, but the old schedule diagnostic
reported zero overlaps for all 34 multicast submissions. Channel 44
received no AWDL actions. Channel 149 parsed 663 actions and reported
34 overlaps, but dropped 27 data frames for missing peers (22 mDNS).
No remote HTTPS request arrived. All three sessions restored iwlwifi;
channel 149 also logged a bus-master-stop timeout before successful
final FLR. Do not interpret queue completions as delivery.

Pinned OWL initializes peer.sync_offset to zero and does not update it
in RX. Its multicast scheduler selects local EAW 0 and 10, even when
a remote peer listens on a different channel at those slots. The old
overlap counts therefore are estimates, not reliable peer timing.

Extended discovery now decodes each accepted action frame's sync and
channel sequence TLVs, records independent peer phase with a bounded
32-entry, two-second cache, and schedules only in currently valid
peers' advertised channel windows. It supports the pinned 16-TU/4-AW
timing format and uses guard intervals; host receipt time is an
approximation, not RF timestamp calibration. MIFs are aligned when
possible, with bounded periodic fallback for bootstrap. For this
fixed-channel experiment only, link-local UDP/5353 multicast may use
a peer's non-common availability window (such as ch6 slot 8); other
multicast retains EAW 0/10. This is not a full multichannel AWDL
implementation. Old action/echo/browse modes keep the original timing.
Unknown-source mDNS may be held in the existing eight-slot/two-second
queue during extended discovery, but it cannot enter TAP unless the
matching source becomes a fresh, valid OWL peer. Non-mDNS unknown
traffic is still dropped.

The passive scans on 44/149 caused firmware to report US. A learned
country is not proof of local regulatory authorization. Do not use
that result to transmit where US is not the actual operating country.
The launcher now requires explicit --reg-country for 5 GHz and refuses
AWDL TX unless the firmware domain agrees with it as well as VALID
and ACTIVE flags. It never forces the country. The operator must
also comply with the applicable local rules.

Rebuild the Intel and OWL components (15 and 10 tests expected) and
repeat discovery on channel 6 with --bt-coex 1 and --ble-beacon.
Look for independent peer clock samples, aligned MIFs, multicast
overlaps, remote AirDrop queries and HTTPS Discover. Some MLD traffic
may expire if no peer is available in the common multicast slots.
The independent clock fixture passed C/C++ Release and ASan/UBSan.
The expanded deferred mDNS fixture passed C Release and ASan/UBSan.
Full integrated build and RF timing are unverified locally.

### P3c3a: bidirectional discovery and rendezvous progress

At 14dbdd6, all 15 Linux and 10 OWL tests passed on CachyOS. All 95
accepted action frames yielded independent peer clocks, 19 MIFs were
aligned, and 13/13 submitted multicast data frames were in predicted
peer windows. 21 of 34 queued IPv6 frames expired, only three MIFs
were received, and just one inbound mDNS frame reached TAP. All
619 TX completions and recovery FLR succeeded. No AirDrop PTR or
remote HTTPS connection was observed in that trial. The earlier
six PTR packets on channel 6 remain a separate valid observation.
RSSI was -79 to -73 dBm; the actual phone has not been identified.

Extended discovery can now schedule a MIF using a fresh timing sample
from a known but incomplete peer that passed the existing OWL action
parser, rather than waiting for that peer's MIF before aligning ours.
Data RX/TX still requires a fresh valid peer; the action-only discovery
change does not authorize unvalidated data. Ready data gets first
opportunity in a narrow rendezvous window rather than being preempted
by the 20ms action pacing. Ordinary local link-local multicast
neighbor solicitation/advertisement uses the discovery windows
needed for DNS-SD and TCP; unrelated multicast stays in common slots.
The existing firmware, channel, frame, RSSI and packet budgets remain.

Discovery-only HTTPS now uses the upstream Everyone StatusCode=100
and application/octet-stream response header. DNS-SD sends up to
five additional PTR browse queries during the 50-second application
session and both unicast and multicast replies for relevant QU
questions, within the announcement budget. It does not connect to
unidentified remote HTTPS services and still refuses file transfers.
Aggregate RF and DNS-SD progress prints every ten seconds, without
printing peer names, addresses or payloads.

Rebuild OWL (11 CTest fixtures) and re-run the actual pinned AirDrop
engine loopback fixture; no Intel rebuild is necessary:

    bash linux/prepare-owl.sh && bash linux/prepare-airdrop.sh
    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --rssi-threshold -85 --discover-probe --ble-beacon --bt-coex 1 --channel 6

Use your own phone in a controlled comparison. Place it within 30 cm
of the laptop. Begin with Wi-Fi and Bluetooth off for the first
10-second progress interval, then turn both on and set Quick Share
visibility to Everyone for 10 minutes with Share with Apple devices
enabled. Observe the next intervals, then select a small image and
open Quick Share's sender list. If appropriate repeat in receive
mode alone. A remote PTR record by itself does not identify the phone.
An actual Apple device in Everyone mode would be an independent
reference, but is not required for this initial comparison.
Stay on channel 6 until local 5 GHz authorization is resolved.

The new C rendezvous policy fixture passed Release and ASan/UBSan.
The modified Python wrapper was syntax checked and passed real IPv6
loopback TLS with local stand-ins for the pinned engine APIs.
The actual pinned engine fixture, integrated OWL build and over-air
changes still require target validation. No hardware test was run
locally.

### P3c3a: identify the operator's test peer before further RF changes

At 00a87d4 the target passed all 11 OWL tests and the real pinned engine
loopback. All 302 accepted actions yielded peer clocks, all 102 MIFs
were aligned, and all 31 queued mDNS packets were submitted. Seven
inbound mDNS packets reached TAP, with no peer-gate drops. All 649
firmware completions and cleanup succeeded. Only six MLD packets
expired. No matching AirDrop PTR, relevant DNS query or HTTPS Discover
arrived. Peak RSSI in each 10-second interval remained -68 to -67 dBm.
These observations do not establish the identity of the phone.

Google calls its Android interoperability extension Mosey and its
radio driver Wonder (see Google product documentation answer 17303423).
Do not assume the Samsung interface has the same name as a Pixel's.
Use a USB ADB connection to your own unlocked phone and compare the
following read-only outputs before and while Quick Share's Apple-device
receive/send screen is open:

    adb shell 'ip -o link show; ip -o -6 addr show scope link'
    adb shell 'pm list packages | grep -Ei "mosey|quickshare|sharelive|interop"'
    adb shell 'ps -A | grep -Ei "mosey|wonder|quickshare|sharelive"'

If an AWDL-related interface exposes its current transmitter MAC,
pass that exact address to the new optional --observe-peer-mac
argument. Use the phone's current session MAC, not a guessed
infrastructure Wi-Fi or Bluetooth address. The observer counts only
matches among the radio's existing forwarded frames, before OWL's
RSSI/parser checks, and reports aggregate action/data/PSF/MIF,
accepted/rejected and RSSI counts every ten seconds and at exit.
No addresses or payloads are logged by the observer. It does not
change RX filtering, TX destination, scheduler, regulatory policy
or peer validity. A match is correlation, not cryptographic identity;
no match is inconclusive if the radio uses another/randomized MAC,
channel, or driver path. Do not try to identify unrelated devices.

    bash linux/prepare-owl.sh
    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --rssi-threshold -85 --discover-probe --ble-beacon --bt-coex 1 --channel 6 --observe-peer-mac PHONE_AWDL_MAC

The new standalone C fixture passed GCC Release and ASan/UBSan.
Twelve OWL tests are expected. No Intel-core or AirDrop-engine
changes. The full OWL build and actual phone correlation must be
verified on the target. If the phone exposes no matching interface,
a real Apple device in Everyone mode is the most useful independent
reference rather than continuing to tune based on unidentified peers.

## P4a: actual upstream station beside AWDL (experimental)

At ea0dea2 all 12 OWL tests passed, but the 60-second run observed zero
frames matching the phone's mosey0/wondertap0 MAC despite 294 parsed
actions and two AirDrop PTR packets from other or unconfirmed peers.
The phone exposed wonder0 with a different MAC. Its cumulative counters
show activity, not a channel or proof of delivery to this laptop.
Use Zsh/Bash syntax: peer_mac=$(adb shell cat /sys/class/net/wonder0/address | tr -d '\r\n').

NekoDrop upstream 62c5c4c documents dual-MAC userspace station + AWDL.
Owly upstream 9d4b0fe documents AX210 8086:2725 exclusive mode; its
concurrent Intel mode is tested on AX211 8086:51f0 only. Do not override
its AX210 quirks to claim proven concurrent operation.

This port now compiles and uses the original WifiStation class and
StaDeviceOf<IwxDevice>, not a new WPA handshake. The Linux TapAdapter
adopts a private inherited nonblocking TAP fd and maps carrier and
Ethernet reads/writes to Linux. The AWDL radio loop demultiplexes
station frames before the AWDL filters, services station timers and
bounded Ethernet TX, and does not enable station yield or pause.
It waits for station association and the existing AWDL handshake
before signaling readiness. Failure to join or loss of the station
aborts, rather than silently continuing in exclusive mode.

The opt-in --keep-wifi launcher prepares the currently connected
NetworkManager WPA2-Personal/DHCP IPv4 profile before PCI takeover.
It reuses that AP's BSSID/channel and current station MAC, creates
nonpersistent host nekosta0 and a memory-only NetworkManager profile,
and gives the PMK in a sealed memfd to the privileged radio only.
The local saved password is read for the selected profile, or prompted
without echo. It is never passed in argv/env, written to disk or sent
elsewhere. The PMK remains sensitive and exists in process memory.
No original NetworkManager profile is changed. After association,
NetworkManager supplies DHCP and routes on nekosta0; the AWDL helper
remains isolated in its existing namespace. Gateway checks run
during the bounded session; three consecutive misses abort and restore.
A successful test proves the local gateway data path, not remote
Internet uptime or successful AirDrop transfer.

    cmake -S linux -B build-linux-p0 -DCMAKE_BUILD_TYPE=Release -DNEKO_BUILD_IWX_CORE=ON
    cmake --build build-linux-p0 -j
    ctest --test-dir build-linux-p0 --output-on-failure
    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --keep-wifi --reg-country VN --rssi-threshold -85 --ble-beacon --bt-coex 1 --channel 6

Use the actual physical country, not a forged firmware domain.
The first implementation is WPA2-Personal only (IPv4 DHCP), 20 MHz,
no STA aggregation/HE, 60s AWDL session, 17s application discovery after
DHCP. Station 5 GHz requires firmware ACTIVE plus actual country match;
it requests a passive scan when needed and refuses unauthorized TX.
Prefer a 2.4 GHz AP for initial validation if the domain is unresolved.
A missing active profile, unsupported security/band or unreachable
original gateway refuses the trial before unbinding. On normal/handled
failure the temporary profile is removed and the old profile reactivated
after verified iwlwifi restoration. A forced kill/kernel failure may
require local recovery.

IMPORTANT: this does not promise uninterrupted TCP sessions. Taking
over the single PCI radio still briefly disconnects iwlwifi; the goal is
to restore network service using the userspace STA during AirDrop rather
than only after AirDrop. A second network interface is needed for a
truly interruption-free transition until an always-on backend is proven.
P4 gateway continuity and AirDrop HTTPS results are separate gates.
The old exclusive probes now require the explicit --allow-wifi-disconnect
flag when launched via run-awdl.py (including historical examples above).
This prevents accidentally running another exclusive session.
No full hardware/NetworkManager
integration test was possible in the container. The Linux TAP descriptor
fixture passed GCC Release and ASan/UBSan; the WPA2 PMK/profile fixture
passed locally. Expect 17 Linux tests and existing 12 OWL tests.

### P4a: country preflight and NetworkManager recovery

190d805 built with all 17 tests passing on the operator's AX210 host.
The existing Wi-Fi was on channel 149. After PCI takeover the firmware
started in world domain and a passive scan learned US, not the declared
VN. The program correctly refused further radio TX; no station join
was attempted. Recovery FLR and iwlwifi binding succeeded, but NM
had not yet recognized the re-created interface.

Check before taking the device away from Linux (requires host iw):

    python3 linux/sta_session.py --check --bdf 0000:c0:00.0 --reg-country VN --channel 6

This reads the associated AP, the actual PHY regulatory domain and
20 MHz channel flags, and verifies the existing DHCP gateway. It
does not change the driver, connection, saved password or radio settings.
The concurrent launcher runs the same preflight automatically. For
5 GHz, the PHY domain must match the declared physical operating
country; disabled, no-IR and radar channels are refused. If the kernel
already reports a mismatched country, stop before unbinding.
If it reports VN but the new firmware forgets the country, request
VN via the normal MCC API once (no fabricated source or override),
then if necessary passively scan just the requested STA/AWDL channels.
Both country agreement and firmware VALID/ACTIVE still required for
5 GHz; radar channels are not supported. If the firmware still
reports US, correct the actual AP region or use an existing 2.4 GHz
connection. Do not declare a false country. No AP settings are changed.

On rollback wait for both the PCI netdev and NM, handle interface
renames, reactivate the original UUID when needed and confirm gateway
reachability before reporting restoration. The retry window is bounded
but individual subprocess timeouts can extend it briefly.

The new regulatory parser and delayed NM recovery fixtures, original
WPA2 PMK fixture, CLI help and Python syntax checks passed locally.
Expect 18 Linux tests after rebuilding. Actual iw output, MCC API
response, STA association and gateway continuity remain unverified
on hardware. The container cannot clone the repository and has no
target NIC. A successful preflight is not a guarantee of successful
post-reset firmware authorization or an interruption-free transition.

### P4a: self-managed PHY preflight

The read-only check at c86abaa refused the operator's actual kernel
output: global VN, AX210 phy16 self-managed US, managed connection
on primary channel 149 (5745 MHz, 80 MHz, reported TX power 22 dBm).
Linux REGULATORY_WIPHY_SELF_MANAGED explicitly permits independent
FW/driver regulatory domains. Alpha2 inequality alone is not a useful
kernel preflight failure for a self-managed PHY.

For 5 GHz concurrent preflight, require global alpha2 to equal the
declared physical country, inspect both global and selected PHY rule
tables, and require each requested 20 MHz channel to be fully covered
by an unconditional rule in both. Compare the reported per-channel
power limit to the more restrictive rule limit. Reject missing rules,
NO-IR, radar, indoor-only, unsupported rule flags, insufficient
bandwidth or excessive reported power. A different PHY alpha2 is
accepted only for a known self-managed domain. The fixture uses the
relevant VN/US rules from the operator's output and synthetic PHY
channel rows. No device settings are modified by the check.

This is a **kernel-side preflight only**, not permission to transmit
with a mismatched firmware domain after PCI reset. The userspace radio
does not yet implement a verified independent TX power clamp or
full regulatory rule enforcement. The existing C++ firmware MCC API
request for the actual country, passive scan and strict country/active
channel gates remain unchanged. If firmware still refuses VN, stop and
restore; do not fake the country or infer RF power from the old
iwlwifi setting. The initial station remains 20 MHz WPA2/DHCP, not
the former 80 MHz kernel connection.

    python3 linux/sta_session.py --check --bdf 0000:c0:00.0 --reg-country VN --channel 6

If the preflight passes, rebuild the radio if the c86abaa C++ changes
have not yet been built. Then run the existing --keep-wifi command.
Preflight cannot guarantee the MCC API response or a seamless Wi-Fi
handoff. The updated Python regression and original profile fixtures
passed locally. No actual kernel PHY, firmware power, or station
association was tested in the container.

### P4a: tolerate exact zero-offset iw channel formatting

At 2a34eae the read-only check refused channel 6 before takeover.
The actual iw PHY info rows were not supplied, so the precise
format mismatch is not yet established. Upstream iw info.c supports
a fractional MHz suffix when NL80211_FREQUENCY_ATTR_OFFSET is present.
Accept standard channel centers with a zero-only decimal suffix and
identical duplicate records, but continue to refuse nonzero offsets,
conflicting records and restricted channels. Run iw under LC_ALL=C.
A failed exact match now prints the candidate channel-number rows,
including other bands, to diagnose the next refusal without a radio
takeover. All existing country and firmware gates remain unchanged.
The expanded regulatory/recovery and WPA2 profile fixtures passed
locally, including zero-offset, nonzero-offset and conflicting rows.
No hardware was exercised.

    python3 linux/sta_session.py --check --bdf 0000:c0:00.0 --reg-country VN --channel 6

### P4a: denied MCC reply is not a channel profile

At ae390b1 all 18 tests and the read-only VN/US preflight passed
on the target. The MCC API request for VN then returned status 4
(ILLEGAL), country 00, and zero channel entries. The Linux port
cleared its channel flags and incorrectly reported a successful
profile update. The subsequent passive scan had no eligible channels.
Recovery FLR, iwlwifi binding, original NM profile and gateway
restoration all succeeded (netdev renamed wlan17).

Linux MCC handling now invalidates cached authorization before the
request and validates response bounds, status, country and nonempty
channel count before accepting any new map. NEW/SAME with a complete
map are accepted. Refusals are distinguished from malformed/transport
errors; the concurrent MCC preflight queries GET_CURRENT once after
a refusal and only a fresh, valid response can populate channel flags.
A later failed MCC notification is checked before any further STA
or AWDL submissions even when the notification handler returns false.
The Windows path is unchanged. No previous channel flags are restored
on error; firmware ACTIVE/VALID and actual-country gates remain.

Do not assume this fixes the firmware's refusal of VN. In particular,
do not repeatedly disconnect a working channel 149 connection just
to retry the same refused MCC. Validate P4 association and DHCP first
with a normal 2.4 GHz WPA2/DHCP connection if available. An existing
2.4 GHz BSSID of the current SSID can be selected in NetworkManager
without permanently changing the router or disabling band steering.
That is a temporary network handoff, not seamless connectivity.
A valid 5 GHz solution still requires verified userspace regulatory
enforcement (including power) or a matching firmware profile.

The standalone MCC reply policy regression passed locally in C++20
Release and ASan/UBSan; the full integrated target build and actual
GET_CURRENT response after a denial still require hardware testing.
Expect 19 Linux tests after rebuilding.

### P4a: bounded Intel v6 device TX power trial on the existing AP

The target built 89a2e9f with 19/19 tests. The only usable network
remains the existing 5 GHz WPA2 AP, channel 149; the similar 2.4 GHz
SSID is a different network and is not available. Do not change AP
configuration or reconnect to another network.

The pinned AX210 API 68 firmware has REDUCE_TX_POWER_CMD command
version 6 in its command-version TLV. The matching historical ABI
is Linux v6.1 drivers/net/wireless/intel/iwlwifi/fw/api/power.h:
16-byte common fields, 96-byte v6 tail. The ordinary SET_DEVICE
mode supplies restrictions for 2.4, 5-low and 5-high bands in 1/8 dBm
units. Do not use the smaller common header from current firmware APIs.

For concurrent sessions involving 5 GHz, the unprivileged read-only
preflight and privileged launcher derive an exact-channel plan from the
global physical-country rules, actual selected PHY rules and per-channel
limits. Every overlapping rule must be unconditional for 20 MHz operation.
The device cap is at least 6 dB below the smallest reported limit and
never above 16 dBm; fail if no margin exists. A differing self-managed
PHY country is supported in this first trial only for AWDL channel 6
and an existing STA on channel 149. Both global and PHY domains must
be known and both tables must authorize those channels. The launcher
passes the derived plan only to the privileged radio; it strips any
inherited plan. It does not alter country settings or override
firmware ACTIVE/VALID flags. The firmware must report one of the two
checked countries, and both channels must be active and free of radar,
DFS and indoor-only requirements. If the kernel domain differs, do not
try to force the global domain; use a passive scan to learn the real
firmware domain. Unexpected domains, unsupported ABI, incomplete
profiles and failed power commands abort before context creation.

The device-wide cap command must complete before either radio context
is created. Later firmware regulatory notices are checked; on a valid
profile update, the cap is reissued before further host data TX.
This uses the standard Intel restriction mechanism, not a claim of
measured EIRP, certified regulatory enforcement, or verified hardware
acceptance. The initial test remains fixed 20 MHz, 60s, WPA2/DHCP.
The original 5 GHz exclusive path keeps its strict same-country gate.
Physical RF output, firmware behavior, and association are not yet
verified on hardware. The operator must use the actual country and
locally permitted radio configuration.

Local C++20 exact v6 payload and plan fixtures passed Release and
ASan/UBSan. The Python intersection/power plan, NM recovery and WPA2
profile fixtures passed. Full Intel compilation and hardware are
not available locally (GitHub clone DNS failure, no AX210). Expect
20 Linux tests. Run read-only preflight first, then at most one
bounded concurrent test from a local console:

    python3 linux/sta_session.py --check --bdf 0000:c0:00.0 --reg-country VN --channel 6
    cmake --build build-linux-p0 -j
    ctest --test-dir build-linux-p0 --output-on-failure
    sudo python3 linux/run-awdl.py --bdf 0000:c0:00.0 --keep-wifi --reg-country VN --rssi-threshold -85 --ble-beacon --bt-coex 1 --channel 6

Expect a bounded power plan before PCI takeover, an actual firmware
domain/profile, a completed v6 device TX power command, STA association,
DHCP and gateway checks; rollback still runs on any failure. There
is still one initial driver handoff and no claim of seamless Wi-Fi.

### P4b: preserve the existing kernel Wi-Fi connection

At a45d78a, 20/20 tests and the 16 dBm software power plan passed
on the operator's AX210, but the bounded passive scan returned no
country notice, leaving the firmware in world domain 00. It refused
TX before the cap command or station context. The original Wi-Fi
profile and gateway returned on wlan18. No concurrent association,
device power command, or AirDrop transaction was demonstrated.

VFIO necessarily replaces iwlwifi and disconnects the managed
station on entry and exit. Even a successful userspace STA session
cannot make that handoff seamless. The user's requirement is to keep
the existing AP association without driver takeover. The old
--keep-wifi name is therefore no longer sufficient consent to take
over the card: that experimental path requires explicit
--accept-driver-handoff, before any setup. Exclusive probes still
require --allow-wifi-disconnect. No automatic fallback.

Owly at 9d4b0fe distinguishes shared (monitor on STA channel),
exclusive (station down), and concurrent (P2P GO on its own channel
plus monitor, STA left associated). AX210 8086:2725 is tested only
in exclusive mode; AX211 8086:51f0 is the confirmed Intel concurrent
case. Its actual nl80211 precondition is support for Station,
P2pGo and Monitor together across two channels (software iftypes
excluded from hardware interface limits). This is an advertised
capability check, not proof of successful concurrent injection.

    python3 linux/kernel_coex.py --bdf 0000:c0:00.0

The new inventory only resolves the existing PCI/netdev/PHY sysfs
paths and queries iw link/phy info. It reports the existing STA
frequency, supported modes, software modes and full combination
limits without reporting SSID or BSSID. It does not scan, add
interfaces, change channels, reset hardware or modify NM.
Use this before designing the kernel-backed path. Do not override
Owly's AX210 mode or start another VFIO run to test this inventory.
The kernel backend is not yet implemented or validated.

The standalone inventory/handoff-policy fixture passed locally.
The full target CTest suite and actual iw output are not verified
in the container. Expect 21 Linux tests if rebuilding, but no build
or sudo is needed to run the new inventory.

### P4b: actual kernel-native concurrent link trial

The operator's AX210 kernel inventory at bb7f542 reported managed,
P2P-GO, P2P-device and software monitor, with one managed plus one
P2P client/GO plus one P2P-device across two channels. The STA is
currently on 5745 MHz (channel 149). This makes the kernel concurrent
path worth testing without taking the PCI device away from iwlwifi.

The new MIT-licensed Rust example uses the pinned Owly 9d4b0fe
owly-radio library's System/nl80211 start_go and Native AWDL driver
directly, following the concurrent setup in its injection backend.
It does not use Owly's mode selection or exclusive fallback, patch the
kernel, unload a module, scan, reset PCI, change regulatory domains,
extract Wi-Fi credentials or write the existing managed connection.
It checks the exact AX210 PCI device and kernel combination, including
the P2P-device slot where supported, and the allowed channel 6.

It creates dedicated nekogo0 and nekomon0 interfaces with a new local
MAC, starts an HT20 GO at 2437 MHz, and starts Owly's actual fixed
AWDL link and nonpersistent nekoawdl0 TAP. It does not provide an AP
authenticator or DHCP server. It refuses existing interface names;
cleanup deletes only GO/monitor instances it created, checking their
ifindices. The private build's Native TAP creation uses IFF_TUN_EXCL,
disables RA/autoconfiguration/forwarding on the new TAP before link-up
and requires NetworkManager to release it. No system Owly config or
service is installed. The native node advertises NekoDrop-Linux, uses
RSSI -85, and disables periodic peer echoes. Only aggregate valid peer
counts and optional matching own-peer presence are printed, not names.
There is no HTTPS receiver or file acceptance in this first kernel
link trial; the TAP is in the host network namespace.

The existing STA's ifindex, PHY, driver, BSSID, NM profile, frequency
and bound gateway reachability must remain intact at every setup
stage, once per sampling loop for 45 seconds, and after cleanup.
Failure stops instead of reconnecting or switching to exclusive.
SIGINT/SIGTERM/SIGHUP request cleanup through signalfd; a hard kill
or firmware/driver failure may require manual inspection of the
temporary interfaces. This is not a guarantee against firmware
crashes or transient Wi-Fi loss between samples. No driver handoff
is intended or performed.

Build as a normal user (Rust 1.88+, git, cargo dependencies):

    bash linux/prepare-kernel-owly.sh

The script archives the clean pinned Owly source into a disposable
build tree, applies the narrowly scoped TAP patch and builds only the
example, with the new BDF test and upstream concurrent setup test.
Then, from a local console:

    sudo ./build-linux-p0/owly-kernel-target/release/examples/neko_kernel_coex 0000:c0:00.0

Optionally append the current unicast MAC of the operator's own
AWDL test device. Expect P4 kernel GO PASS, P4 kernel AWDL ready,
periodic continuity/peer counts, and P4 kernel concurrent Wi-Fi
continuity PASS. A zero peer count is not proof of working AirDrop.
The old VFIO launcher is not involved. If the GO/monitor/firmware
fails, stop and inspect the error, do not retry exclusive mode.

Locally verified shell syntax and the TAP patch regression only.
The container has no Rust toolchain, cannot clone GitHub via git,
and has no target NIC, so the Rust compilation, upstream test and
hardware behavior must be confirmed on the operator's machine.

### P4b result and P4c: kernel-native application discovery

On 5d74511 the AX210 passed the actual 45-second kernel-native
trial: STA 5745 MHz, GO 2437 MHz, 42 successful continuity samples,
two valid AWDL peers at peak, and successful cleanup and post-check.
The peers were not correlated with the operator's own phone. This
does not establish AirDrop application discovery or file transfer.

The next opt-in trial keeps the successful radio setup, adds a
private named network namespace and creates the native TAP and its
rtnetlink socket inside it. The monitor packet socket remains in the
host namespace. The isolated TAP is awdl0 (only loopback and the
nonpersistent TAP, no default route, no forwarding/RA/autoconfiguration).
The existing pinned winawdl DNS-SD and HTTPS discovery helper runs
as the original non-root sudo user, without supplemental groups or
new privileges. No file acceptance, no driver handoff, no exclusive
fallback, no changes to the managed STA. The default P4b command
remains a 45-second link-only trial.

Prepare the pinned engine and private Owly build as your normal user:

    bash linux/prepare-airdrop.sh
    bash linux/prepare-kernel-owly.sh

From a local console, enable Quick Share with Apple devices on the
operator's phone and run:

    sudo ./build-linux-p0/owly-kernel-target/release/examples/neko_kernel_coex 0000:c0:00.0 --discover "$PWD" --ble-beacon

The optional BLE helper uses the existing powered hci0 and anonymous
wake advertisement; omit --ble-beacon to compare without it. Its
preflight must pass before radio changes. A known own AWDL transmitter
MAC can still be supplied as the positional argument before --discover.
The application advertises for 50 seconds during a 70-second bounded
radio trial. Both application status and sampled Wi-Fi continuity are
reported separately. A remote /Discover served, successful link
checks, cleanup and post-check are required for P4c success. This is
not /Ask or /Upload and does not prove which peer made the request.
If the application does not receive /Discover, retain the successful
kernel link path and inspect mDNS and HTTPS counters. Do not retry
with VFIO. On hard kill a named nekodrop-kernel-PID-nonce namespace
may remain; inspect it manually instead of deleting unrelated namespaces.
Rust compile and hardware behavior of this namespace extension still
require target validation.

### P4c result and P4c1: locate the native data-plane failure

At 36bcf9e the target passed the Rust tests, real winawdl loopback
fixture, isolated TAP setup, BlueZ registration, all 65 sampled Wi-Fi
continuity checks over 70 seconds and cleanup. Peak valid peers: 3,
not correlated to the operator's own device. The application submitted
25 announcements and 5 browse queries but accepted no remote queries
or AirDrop PTRs and served zero HTTPS connections. Do not infer radio
transmission from a successful UDP send, or application discovery from
an AWDL action peer.

The follow-up uses exactly the same radio policy, channel 6, namespace,
BLE and discovery-only mode. It patches only the disposable Owly
source to publish aggregate counters: host TAP IPv6/mDNS reads,
AWDL node action/data/scheduler/queue stats, full packet-socket writes
(group/unicast/action), errors/retries/short writes, received AWDL
action/data by radiotap frequency (6/44/149/other/unknown), data
addressed to our trial MAC or multicast, peer IPv6/mDNS deliveries,
TAP write failures and neighbor-install results. Direct IPv6 UDP
5353 counters do not classify packets with extension headers.
The Python helper additionally reports raw socket receive and
rejection totals. No payloads, peer names, or addresses are logged.
Kernel submission success is NOT an over-air TX completion or ACK.

Use the same P4c command, refresh Apple-compatible Quick Share on
your own phone after "P3c3 DISCOVER ready", and leave the radio
running for the full observation. A known own AWDL transmitter MAC
may be appended before --discover; do not substitute the AP/Bluetooth
or ordinary station MAC. If available, an owned Apple device provides
an independent interoperability comparison. No file transfer is
enabled. Inspect P4 AWDL STATS, P4 native final, and P4c mDNS counters
before changing channel or RF behavior. Intel upstream quirks
recommend channel 6; do not override regulations or disconnect STA
to investigate this failure. Actual Rust compilation and the new
counters on the target remain to be verified.

### P4c1 result and P4c2: fixed-channel RX and transmit-status comparison

At 6ad6d98 the target passed all build fixtures and all 65 Wi-Fi
continuity samples. Peak valid peers: 5 (own device not identified).
The native path read 31 host mDNS packets and submitted all 38 IPv6
multicast and 1695 action frames without packet-socket errors, retry,
short write, node queue expiry or overflow. Six neighbor installs
succeeded. It received 432 AWDL actions (204 on channel 6, 228 on
149) and zero parsed AWDL data frames, zero application mDNS packets,
zero HTTPS connections. Successful write is not a radio TX completion.

A single passive monitor observes both active channel contexts on
this hardware, while the node advertises a fixed channel 6 schedule.
Add an optional controlled RX-channel gate: count all parsed
received AWDL frames before filtering, but feed only frames explicitly
reported on channel 6 to the fixed-channel engine. This is an
experiment, not proof that off-channel input caused the failure.
No channel, regulatory, station, TX rate or firmware change is made.
Unknown-frequency input is rejected only in strict mode. The default
without the flag preserves the previous receive-channel policy.

The private monitor also counts radiotap TX_FLAGS reports matching
our generated AWDL source MAC and action/data format, separately for
action, group and unicast. These reports are excluded from engine
RX. PACKET_IGNORE_OUTGOING remains enabled so ordinary outgoing
socket copies are not counted. Report frequency may be unknown;
a missing report is not proof of transmission failure. The raw FAIL
bit is not a reliable success indicator for multicast or NO_ACK.
A separate owned receiver is still needed to prove over-air delivery.

Run the strict comparison from the repository root:

    sudo ./build-linux-p0/owly-kernel-target/release/examples/neko_kernel_coex 0000:c0:00.0 --discover "$PWD" --ble-beacon --strict-rx-channel

Rebuild the private Owly trial first. Refresh the phone's compatible
sharing screen after discovery readiness. For the baseline, omit
--strict-rx-channel. If the operator has an independent known-good
AirDrop sender or second radio, use it to discriminate device
interoperability from RF behavior. Do not assume a nearby peer belongs
to the operator. This remains discovery-only, no file reception.
Actual compilation and target hardware behavior need verification.

### P4c2 result and P4c3: correlate the actual test sender

At 6b4b773 the target passed all build fixtures and 65/65 Wi-Fi
continuity samples. The strict channel gate delivered 248 channel-6
actions to the node; another 285 actions were heard on channel 149.
The packet socket submitted 1695 actions and 38 multicast frames,
with 1694 action and 38 multicast TX status reports and zero raw
FAIL flags. All 1732 status reports lacked frequency. A multicast
or NO_ACK status is not confirmation of over-air reception.
Peak valid peers: 4. Zero AWDL data, mDNS socket RX or HTTPS
connections. Strict RX did not resolve discovery. Do not conclude
that the phone received the laptop's frames or that its MAC is
among those peers.

The previous Android tests exposed wonder0 with a MAC different
from mosey0/wondertap0. Before the next run, use USB ADB on the
operator's unlocked phone while the Apple-compatible sharing screen
is active, and read its CURRENT wonder0 MAC. Do not substitute a
Bluetooth or infrastructure station address. MACs may rotate.

For bash (or run this block via bash from fish):

    peer_mac=$(adb shell cat /sys/class/net/wonder0/address | tr -d '\r\n')
    printf 'Own phone candidate: %s\n' "$peer_mac"
    sudo ./build-linux-p0/owly-kernel-target/release/examples/neko_kernel_coex 0000:c0:00.0 "$peer_mac" --discover "$PWD" --ble-beacon --strict-rx-channel

The optional positional MAC now also enables raw selected-target
counters before channel and RSSI/peer gates: target-action-freq,
target-data-freq and target-other-freq, in [6,44,149,other,unknown]
order. TX status reports are excluded. The existing own-target-seen
flag still reflects valid AWDL peers only. No payload/address logs,
no RF or firmware change. If the candidate is absent, inspect
phone interfaces while the sharing screen is open, then verify on
an owned known-good Apple sender or an independent monitor radio.
A zero candidate count is inconclusive if Android uses a different
transmitter MAC or radio path. Do not identify unrelated peers.

For independent over-air verification, read the generated trial
GO MAC from /sys/class/net/nekogo0/address while the trial runs,
and capture only frames with that transmitter and the AWDL BSSID
on an already configured separate channel-6 monitor. Check the
same on 149 if available. Never retune the connected AX210 itself.
Only an independent receiver can verify the actual RF channel
and delivery; further tuning based solely on local status is not
justified. A user-controlled 2.4 GHz channel-6 AP can provide a
separate same-channel comparison if switching the STA manually is
acceptable; the trial never switches it itself.
The additional Rust classification fixture and hardware behavior
still need target validation.

### P4c4: align the bounded BLE wake helper with Owly 0.5.0

At 73fa943 the repeated native trials retained Wi-Fi continuity and
packet-socket TX status but yielded zero parsed remote AWDL data or
HTTPS discovery. On the operator's Samsung, wonder0 was confirmed
to expose IEEE802_11_RADIO (type 803). A filtered capture was empty,
and in Receive mode the interface disappeared while capturing.
These observations do not establish over-air delivery or failure:
the interface can be recreated and is not an independent calibrated
monitor. A receiver-to-receiver trial is not expected to prove
HTTPS /Discover.

The original Python BLE helper emitted v1, a non-connectable
broadcast, unspecified advertising interval and random contact hashes.
Pinned Owly 0.5.0 docs/SPEC.md BLE-2/BLE-3/BLE-5 and
crates/owly-airdrop/src/proto/ble.rs specify v3 with a random
three-byte tag, zero contact hashes for anonymous Everyone-mode
tests, and a connectable advertisement at 100 ms. Align the private
helper with this upstream recommendation. This is a protocol
correction, not proof of a Samsung interoperability fix. The
requested advertising interval is not an RF measurement. Do not
change Bluetooth controller settings or register a GATT service.
The advertisement remains explicitly opt-in and bounded to 55 s.

    python3 -B linux/awdl_ble.py --self-test

No Rust rebuild is needed when the existing 73fa943 binary is
present; it loads the Python helper from the repository at runtime.
Repeat the previous --discover --ble-beacon --strict-rx-channel
command with a current own-device MAC only if available. Start with
the phone in Receive/Everyone to compare wake behavior, then Send
to test /Discover. If the firmware destroys wonder0, mark capture
as interrupted rather than zero RF reception. A real Apple device
or independent monitor remains the decisive positive control.

### P4c5: independently select the AWDL social channel, never retune STA

At 2f77894 the BLE v3 fixture and BlueZ registration passed. After the
operator moved from the office to home, the associated STA was on
5805 MHz (channel 161) instead of 5745 MHz (149). The 70-second trial
passed 64 sampled Wi-Fi continuity checks, submitted 1692 action and
38 group frames with matching status reports, and received no AWDL
actions or data. This is a changed RF environment, not a controlled
channel A/B test. No conclusion about BLE or channel 161 follows.

The operator requires the existing Wi-Fi association, band, router
configuration and kernel iwlwifi driver to remain intact. Do not ask
the operator to move the STA to 2.4 GHz or change the AP channel.

The private trial now accepts an explicit `--awdl-channel 6|44|149`.
Default remains 6 (the pinned upstream Intel recommendation).
GO frequency, announced AWDL channel, strict RX frequency and the
runtime GO check all use the selected channel. A new preflight-only
mode reads the current STA and PHY to show which social channels are
eligible under the advertised interface combinations and regulatory
flags. It creates no radio interfaces. Eligibility does not guarantee
START_AP or RF delivery; the kernel/firmware is the final authority.
No IR, disabled, DFS/radar, missing frequencies and unsupported
combinations are blocked. Regulatory and association checks are
repeated before START_AP. No regdom override, no automatic fallback,
no channel scan/retune on the STA, and no firmware changes.
On a failed GO start or association check the trial stops and cleans
up its own resources. Hardware bugs or natural roaming can still
interrupt a link; sampled continuity is not an uptime guarantee.

Rebuild once as a normal user, then list candidates:

    bash linux/prepare-kernel-owly.sh
    sudo ./build-linux-p0/owly-kernel-target/release/examples/neko_kernel_coex 0000:c0:00.0 --list-awdl-channels

For a single explicit 5 GHz AWDL comparison, only if channel 149 is
reported ELIGIBLE:

    sudo ./build-linux-p0/owly-kernel-target/release/examples/neko_kernel_coex 0000:c0:00.0 --discover "$PWD" --ble-beacon --strict-rx-channel --awdl-channel 149

Channel 44 is another opt-in candidate if eligible. Keep the phone
in Apple-compatible Send mode for the discovery test. Do not assume
matching 5 GHz band or overlapping wide STA channel means the same
20 MHz primary/channel context. Upstream Intel interoperability on
5 GHz remains unproven for this AX210; this is a bounded experiment,
not a new default. If all alternatives are blocked, retain the
original channel 6 and use an independent receiver/known-good
Apple sender, not a regulatory or connection workaround.

Two example tests cover the channel allow-list, mapping, flags and
interface combination checks. The native RX gate already supports
6, 44 and 149. Actual Rust compilation, GO startup and interoperability
require local target validation. Application helper, BLE v3,
namespace isolation and cleanup policy are otherwise unchanged.

### P5a: count own-device frames at the Intel transport RX tracepoint

P4c5 builds and all eight tests passed on the operator's host.
Channel 6 and 149 were eligible; 44 was No IR and remains blocked.
The phone's own wonder0 capture showed its actual AWDL transmitter
is mosey0/wondertap0, not the wonder0 transport address. Three
outbound MIFs announced 16/16 slots on 149; their TX radiotap only
contained rate, not measured RF frequency. With matching target
and GO 149, a simultaneous phone capture counted 225 local TX and
zero NekoDrop frames; P4 received zero target frames. A tcpdump on
nekomon0 independently saw no target. The subsequent radio-only
trace confirmed driver add/assign/change/unassign/remove of the
5745 MHz GO context, 41 sampled STA checks, 1127 TX submissions and
statuses and zero target RX. These do not establish over-air TX
or firmware airtime. STA stayed on 5805 MHz/80 MHz throughout.

The AX210 reports Intel firmware RX tracepoints and module BTF.
P5a adds a bounded, opt-in diagnostic using the existing
iwlwifi:iwlwifi_dev_rx tracepoint. See Linux
drivers/net/wireless/intel/iwlwifi/iwl-devtrace.h and
iwl-devtrace-iwlwifi.h: hdr_offset is relative to the command
header after the initial four-byte length field. The probe obtains
the actual fixed field offsets from the running kernel tracepoint
format, requires the expected field widths and dynamic locations,
and validates the interpretation against frames from the currently
associated AP before starting the existing radio-only trial.
It counts selected PCI-device events, MPDUs, AP transmitter frames,
and the operator-selected phone's transmitter frames and AWDL
classification. It reads no higher-layer payload. No PCAP, packet
export, trace ring recording, map pins or tracefs enable changes.
The eBPF link and maps are owned by this process and closed in
finally (and by the kernel on process exit). Instrumentation adds
some CPU overhead; abort on unsupported layout or failed positive
control. No scan, retune, regdomain override, driver reload or
firmware configuration changes are requested.

Prerequisites: Python 3, clang supporting bpfel, libbpf.so.1,
existing compiled P4c5 example, tracepoint availability and root
BPF permissions. Do not install anything or mount debugfs/bpffs
automatically. The probe first runs a benign gateway ping on the
existing STA. No GO is created if the positive control fails.
Run as a normal user from repository root:

    python3 -B linux/iwl_rx_probe.py --self-test
    sudo -v
    peer_mac=$(adb shell -n 'su -c "cat /sys/class/net/mosey0/address"' | tr -d '\r\n')
    sudo python3 -B linux/iwl_rx_probe.py --bdf 0000:c0:00.0 --sta wlan18 --target "$peer_mac" --awdl-channel 149

Use bash for the shell variable assignment. Keep the user's phone
in Send; check its target MAC remains unchanged. No Rust rebuild
is needed. A target at the Intel tracepoint but not the monitor
localizes the loss after the tracepoint; a zero target with a
positive AP control does not distinguish RF transmission failure
from firmware filtering or unobserved receive paths. This is a
diagnostic, not a driver fix. No hardware or kernel verifier test
has yet been performed for the new probe.

#### P5a target result (CachyOS 7.3.8-1, AX210 firmware 89)

At 8872b53 the probe compiled and attached with the running kernel's
tracepoint layout (dev=8, hdr_offset=14, rxbuf=16). Baseline:
227 selected events, 152 MPDUs, 152 associated-AP transmitter frames,
zero layout errors. During the radio-only GO 149 trial:
7898 selected events, 4966 MPDUs, 4916 associated-AP transmitter
frames, zero selected-phone frames, zero layout errors. P4 reported
41 sampled STA continuity checks, 1090 action and 27 group submissions,
1116 TX statuses, zero status failure flags, zero target RX. BPF
cleanup succeeded. Neither local TX status nor prior phone outbound
captures establish actual RF transmission on the advertised channel.
The phone's transmitter and schedule were not independently
revalidated during this particular P5a trial.

The positive control validates this tracepoint's MPDU offset and
device selection for received AP traffic. The result does not locate
a loss between the tracepoint and Owly, because the selected target
did not appear at the tracepoint. It does not rule out unobserved
firmware RX paths, changing phone state, airtime/channel-context
scheduling or RF delivery. Do not infer that Intel hardware is
incapable of AWDL or that a particular firmware filter is proved
to be the root cause.

Source audit of CachyOS/linux tag cachyos-7.3.8-1:
- drivers/net/wireless/intel/iwlwifi/mvm/mac-ctxt.c
  (blob b2c5be22c293cfb049c3174551fd6d8c6212f7d9):
  GO uses the ordinary AP filter initialization; monitor listener
  requests MAC_FILTER_IN_PROMISC and MAC_FILTER_IN_CONTROL_AND_MGMT.
  This supports a hypothesis of firmware filtering for foreign-BSSID
  AWDL frames. It is not an on-air observation.
- drivers/net/wireless/intel/iwlwifi/mvm/mld-mac.c
  (blob b65825747b9dd0c1b357371220c483c37a77af6a):
  the MLD API has a separate MAC configuration path. Determine
  the active firmware API before designing a driver patch.

Stop repeated identical GO/monitor and application discovery trials.
The next high-information experiment is a physically independent
receiver on 5745 MHz (second radio or known-good Apple peer nearby),
correlating only the two operator-owned transmitters. Keep the
AX210 STA association and bandwidth unchanged. An ordinary Apple
peer is a functional positive control, not a substitute for
channel-specific RF capture. If independent RF confirms phone AWDL
reaches the location but Intel tracepoint misses it, investigate the
GO firmware filter and RX context. If NekoDrop frames do not appear
over air, investigate TX context and firmware scheduling first.
Do not force active monitor, override regulatory constraints, issue
raw firmware configuration commands, livepatch/reload modules,
or disconnect the STA. An offline driver prototype can be reviewed
without installation; activating it would require separately
authorized downtime. No driver change is included in this milestone.

### P5b: validate the selected peer's IPv6 data path

On the next day's unchanged infrastructure association (STA primary
149, phy0/wlan0), P5a recorded 398 selected Samsung AWDL action
frames at the Intel transport tracepoint and 397 at the monitor,
823 total AWDL actions, 3 valid peers, zero data and 43 sampled
STA checks. A nearby Apple device and Samsung were used as the
discovery positive control. This proves that the unmodified
AX210/iwlwifi RX path can deliver these frames; a driver patch
is not currently justified. This is not a confirmed file transfer
or proof of NekoDrop RF TX. The following discovery trial got 739
raw AWDL actions on 149, 5 valid peers and 66 STA checks but no
selected target, no data, no mDNS receive and no HTTPS. Peers
appeared late (around 40 seconds); target rotation or activation
state was not revalidated.

Keep the existing STA, driver and regulatory settings unchanged.
P5b makes three bounded changes:
- Use conventional HTTPS port 8770 for the ephemeral listener and
  its DNS-SD SRV record. The pinned WinAWDL helper default was
  8771, which is valid with resolved SRV but incompatible with
  Owly SPEC DISC-5's optional direct port-8770 fallback. This is
  a compatibility improvement, not evidence of the RF root cause.
- Keep the discovery-only listener running 70 seconds and the
  radio trial 90 seconds, rather than 50 and 70; increase the
  bounded browse count accordingly. The BLE sender wake beacon
  remains opt-in and 55 seconds maximum.
- Explicit --probe-peer requires --discover, the operator's own
  target MAC, and the system ping binary. When that exact peer
  appears in the engine's live peer table, run one bounded
  3-request ICMPv6 ping to its derived link-local address, bound
  to awdl0 in the existing private namespace. Never probe other
  peers. Report echo outcome separately from /Discover; no reply
  can also mean ICMP policy. If the selected peer never appears,
  report NOT ATTEMPTED instead of treating silence as a data
  path failure. The child is included in existing cleanup.

Run the normal-user Rust build and discovery self-test:

    bash linux/prepare-kernel-owly.sh
    python3 -B linux/awdl_discover.py --engine-dir "$PWD/build-linux-p0/winawdl-src/airdrop" --self-test

With Samsung in an active Apple-compatible Send session, obtain
its current mosey0 MAC just before launch; keep the session
active, and revalidate MAC after the run. In bash:

    sudo -v
    peer_mac=$(adb shell -n 'su -c "cat /sys/class/net/mosey0/address"' | tr -d '\r\n')
    sudo ./build-linux-p0/owly-kernel-target/release/examples/neko_kernel_coex 0000:c0:00.0 "$peer_mac" --discover "$PWD" --ble-beacon --strict-rx-channel --awdl-channel 149 --probe-peer

A successful targeted echo would demonstrate bidirectional IPv6
data, independently of mDNS and HTTPS; an echo failure alone
cannot establish firmware/RF failure. File acceptance remains
disabled. Actual Rust build, Python loopback and hardware trial
are pending local validation.
