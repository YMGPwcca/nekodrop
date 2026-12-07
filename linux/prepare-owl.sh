#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# OWL commit used by NekoDrop's pinned winawdl dependency.
set -Eeuo pipefail
[[ $EUID != 0 ]] || { echo 'Build OWL as your normal user, not root' >&2; exit 2; }
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
pin=da255a70f221784c836d943dd3f243bc798f223b
radiotap_pin=94984dd829a605a2d7af55241145c159607f3b30
src="$root/build-linux-p0/owl-src"
build="$root/build-linux-p0/owl-build"
mkdir -p -- "$root/build-linux-p0"
if [[ ! -e $src ]]; then
  git init "$src"
  git -C "$src" remote add origin https://github.com/seemoo-lab/owl.git
  git -C "$src" fetch --depth=1 origin "$pin"
  git -C "$src" checkout --detach FETCH_HEAD
fi
[[ $(git -C "$src" rev-parse HEAD) == "$pin" && -z $(git -C "$src" status --porcelain --untracked-files=all --ignore-submodules=none) ]] ||
  { echo 'OWL source is not the clean pinned commit; refusing to build' >&2; exit 1; }
# OWL stores radiotap as a gitlink, not ordinary source files. Initialize it
# on every invocation so an existing incomplete checkout also recovers.
# googletest is unnecessary for our independent protocol build.
[[ $(git -C "$src" ls-tree HEAD radiotap | awk '{print $3}') == "$radiotap_pin" ]] ||
  { echo 'Unexpected OWL radiotap gitlink' >&2; exit 1; }
git -C "$src" submodule update --init --depth=1 --checkout -- radiotap
[[ $(git -C "$src/radiotap" rev-parse HEAD) == "$radiotap_pin" && -f "$src/radiotap/radiotap.c" && -f "$src/radiotap/radiotap.h" && -z $(git -C "$src" status --porcelain --untracked-files=all --ignore-submodules=none) ]] ||
  { echo 'radiotap source is not the clean pinned commit; refusing to build' >&2; exit 1; }
echo "Verified OWL radiotap $radiotap_pin"
cmake -S "$root/linux/owl" -B "$build" -DCMAKE_BUILD_TYPE=Release -DOWL_SOURCE_DIR="$src"
cmake --build "$build" -j"$(nproc)"
ctest --test-dir "$build" --output-on-failure
