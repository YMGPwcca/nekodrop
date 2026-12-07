#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Fetch only the AX210 files pinned by upstream scripts/fetch-deps.ps1.
set -Eeuo pipefail
pin=96ff71e0211789239f6fbf6b64ac8e7fd22b41aa
base=https://raw.githubusercontent.com/retropineaple/ForbiddenItlwm/$pin/itlwm/firmware
dest=${1:-build-linux-p0/firmware}
[[ $# -le 1 && $EUID != 0 ]] || { echo 'Run as a normal user: prepare-ax210-firmware.sh [output-directory]' >&2; exit 2; }
mkdir -p -- "$dest"
tmp=$(mktemp -d "$dest/.ax210-fw.XXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
fetch() {
  local name=$1 hash=$2
  if [[ -f $dest/$name && $(git hash-object -- "$dest/$name") == "$hash" ]]; then
    echo "Verified existing $name"; return
  fi
  [[ ! -e $dest/$name && ! -L $dest/$name ]] || { echo "Refusing to overwrite unexpected $dest/$name" >&2; return 1; }
  curl --fail --location --silent --show-error --proto '=https' --proto-redir '=https' --retry 2 --output "$tmp/$name" "$base/$name"
  [[ $(git hash-object -- "$tmp/$name") == "$hash" ]] || { echo "Firmware hash mismatch: $name" >&2; return 1; }
  mv -- "$tmp/$name" "$dest/$name"
  echo "Verified $name ($hash)"
}
fetch iwlwifi-ty-a0-gf-a0-68.ucode c543951f5dee5983ebf25eb41467bde12b3b4174
fetch iwlwifi-ty-a0-gf-a0.pnvm 2da5cf91e09391bb8d37977c30e40ab1676b9216
printf 'AX210 firmware prepared in %s (not installed or loaded)\n' "$dest"
