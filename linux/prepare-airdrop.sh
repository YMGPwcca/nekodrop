#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Pinned AirDrop application dependency used by NekoDrop upstream.
set -Eeuo pipefail
[[ $EUID != 0 ]] || { echo 'Prepare AirDrop as your normal user' >&2; exit 2; }
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
pin=0db7031589dc2bca03c0893db341176376962047
src="$root/build-linux-p0/winawdl-src"
command -v openssl >/dev/null || { echo 'OpenSSL is required' >&2; exit 2; }
mkdir -p -- "$root/build-linux-p0"
if [[ ! -e $src ]]; then
  git init "$src"
  git -C "$src" remote add origin https://github.com/raph559/winawdl.git
  git -C "$src" fetch --depth=1 origin "$pin"
  git -C "$src" checkout --detach FETCH_HEAD
fi
[[ $(git -C "$src" rev-parse HEAD) == "$pin" &&
   -z $(git -C "$src" status --porcelain --untracked-files=all --ignore-submodules=none) &&
   -f "$src/airdrop/receiver.py" && -f "$src/airdrop/mdns.py" ]] ||
  { echo 'winawdl is not the clean pinned commit; refusing to use it' >&2; exit 1; }
echo "Verified winawdl $pin"
python3 -I -B "$root/linux/awdl_discover.py" --self-test --engine-dir "$src/airdrop"
