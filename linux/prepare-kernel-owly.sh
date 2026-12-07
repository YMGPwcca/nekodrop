#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -Eeuo pipefail
[[ $EUID != 0 ]] || { echo 'Build as normal user, not sudo' >&2; exit 2; }
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
pin=9d4b0fe23ba0625922eb500115093a0d738da749
base="$root/build-linux-p0"
src="$base/owly-kernel-src"
target="$base/owly-kernel-target"
command -v cargo >/dev/null || { echo 'Rust/cargo >=1.88 required' >&2; exit 2; }
mkdir -p -- "$base"
if [[ ! -e $src ]]; then
  git init "$src"
  git -C "$src" remote add origin https://github.com/t4t5/owly.git
  git -C "$src" fetch --depth=1 origin "$pin"
  git -C "$src" checkout --detach FETCH_HEAD
fi
[[ $(git -C "$src" rev-parse HEAD) == "$pin" && -z $(git -C "$src" status --porcelain --untracked-files=all) ]] ||
  { echo 'Expected clean pinned Owly checkout' >&2; exit 1; }
work=$(mktemp -d "$base/owly-kernel-work.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
git -C "$src" archive "$pin" | tar -xf - -C "$work"
mkdir -p "$work/crates/owly-radio/examples"
cp "$root/linux/kernel/neko_kernel_coex.rs" "$work/crates/owly-radio/examples/neko_kernel_coex.rs"
python3 -B "$root/linux/kernel/patch-native.py" --self-test
python3 -B "$root/linux/kernel/patch-native.py" "$work/crates/owly-radio/src/native.rs"
python3 -B "$root/linux/kernel/patch-telemetry.py" --self-test
python3 -B "$root/linux/kernel/patch-telemetry.py" "$work/crates/owly-radio/src/native.rs" "$work/crates/owly-awdl/src/driver.rs"
export CARGO_TARGET_DIR="$target"
cd "$work"
cargo test --release --locked -p owly-radio --lib neko_diagnostic_tests
cargo test --release --locked -p owly-radio --example neko_kernel_coex
cargo test --release --locked -p owly-radio --test injection concurrent_mode_runs_a_go_beside_the_station
cargo build --release --locked -p owly-radio --example neko_kernel_coex
echo "Built $target/release/examples/neko_kernel_coex; no installation or network changes"
