#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Local console only. Explicit, temporary per-device binding; no persistent config.
set -Eeuo pipefail
export LC_ALL=C
if [[ $# != 3 || $EUID != 0 ]]; then
  echo 'Usage (local console, as root): vfio-smoke.sh {--accept-wifi-disconnect|--accept-firmware-boot|--accept-firmware-init|--accept-radio-rx|--accept-radio-tx|--accept-awdl-link} <AX210 BDF> <probe executable>' >&2
  exit 2
fi
active=0
case "$1" in
  --accept-wifi-disconnect) mode=--probe ;;
  --accept-firmware-boot) active=1; mode=--boot ;;
  --accept-firmware-init) active=1; mode=--init ;;
  --accept-radio-rx) active=1; mode=--radio-rx ;;
  --accept-radio-tx) active=1; mode=--radio-tx ;;
  --accept-awdl-link) active=1; mode=--awdl-link ;;
  *) echo 'Unknown probe mode' >&2; exit 2 ;;
esac
if [[ $active == 1 ]]; then
  command -v timeout >/dev/null || { echo 'timeout required' >&2; exit 1; }
  echo "Firmware test ($mode): Wi-Fi disconnect and device DMA will occur."
fi
bdf=$2
[[ $bdf =~ ^[0-9a-f]{4}:[0-9a-f]{2}:[01][0-9a-f]\.[0-7]$ ]] || { echo 'Invalid BDF' >&2; exit 2; }
probe=$(realpath -e -- "$3")
[[ -f $probe && -x $probe ]] || { echo 'Probe executable not found' >&2; exit 2; }
d=/sys/bus/pci/devices/$bdf
driver() { if [[ -L $d/driver ]]; then basename "$(readlink "$d/driver")"; fi; }
[[ $(cat "$d/vendor") == 0x8086 && $(cat "$d/device") == 0x2725 && $(driver) == iwlwifi ]] || { echo 'Expected AX210 currently owned by iwlwifi' >&2; exit 1; }
[[ -L $d/iommu_group ]] || { echo 'No IOMMU group' >&2; exit 1; }
shopt -s nullglob
members=("$d"/iommu_group/devices/*)
[[ ${#members[@]} == 1 && ${members[0]##*/} == "$bdf" ]] || { echo 'IOMMU group not isolated' >&2; exit 1; }
old_reset=$(cat "$d/reset_method")
[[ " $old_reset " == *' flr '* ]] || { echo 'FLR unavailable' >&2; exit 1; }
old_override=$(cat "$d/driver_override")
[[ -z $old_override || $old_override == '(null)' ]] || { echo 'Existing driver override; refusing to change it' >&2; exit 1; }
modprobe vfio-pci
[[ -e /dev/vfio/vfio ]] || { echo 'Legacy VFIO container unavailable; no driver changes made' >&2; exit 1; }
cleanup() {
  local rc=$? failed=0 cur
  trap - EXIT INT TERM HUP
  set +e
  cur=$(driver)
  # In active mode, including a timed-out or killed child, require an
  # additional sysfs FLR before handing the device back to iwlwifi.
  if [[ $active == 1 && $cur == vfio-pci ]]; then
    if ! printf '1\n' > "$d/reset"; then
      echo 'FINAL FLR FAILED: leaving AX210 bound to VFIO; reboot locally' >&2
      exit 1
    fi
    echo 'Recovery FLR PASS'
  fi
  if [[ $cur == vfio-pci ]]; then printf '%s\n' "$bdf" > /sys/bus/pci/drivers/vfio-pci/unbind || failed=1; fi
  printf '\n' > "$d/driver_override" || failed=1
  cur=$(driver)
  if [[ -z $cur ]]; then printf '%s\n' "$bdf" > /sys/bus/pci/drivers/iwlwifi/bind || failed=1; fi
  printf '%s\n' "$old_reset" > "$d/reset_method" || failed=1
  if [[ $(driver) != iwlwifi || $failed != 0 ]]; then
    echo 'RESTORE FAILED: inspect PCI driver/override; reboot locally if needed' >&2
    exit 1
  fi
  echo 'Restored iwlwifi and previous reset_method (Wi-Fi reconnection may take a moment).'
  exit "$rc"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
printf '%s\n' flr > "$d/reset_method"
printf '%s\n' vfio-pci > "$d/driver_override"
printf '%s\n' "$bdf" > /sys/bus/pci/drivers/iwlwifi/unbind
if [[ $(driver) != vfio-pci ]]; then printf '%s\n' "$bdf" > /sys/bus/pci/drivers/vfio-pci/bind; fi
if [[ $active == 1 ]]; then
  duration=45s
  if [[ $mode == --awdl-link && ${NEKO_AWDL_LONG_DISCOVERY:-0} == 1 ]]; then
    duration=90s
  fi
  timeout --signal=TERM --kill-after=5s "$duration" "$probe" "$mode" "$bdf"
else
  "$probe" "$mode" "$bdf"
fi
