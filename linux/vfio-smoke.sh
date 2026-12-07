#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Local console only. Explicit, temporary per-device binding; no persistent config.
set -Eeuo pipefail
export LC_ALL=C
if [[ $# != 3 || $1 != --accept-wifi-disconnect || $EUID != 0 ]]; then
  echo 'Usage (local console, as root): vfio-smoke.sh --accept-wifi-disconnect <AX210 BDF> <built neko_vfio_probe>' >&2
  exit 2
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
"$probe" --probe "$bdf"
