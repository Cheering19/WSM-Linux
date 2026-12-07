#!/usr/bin/env bash
# Builds and stages the Linux reims-vgpu + QEMU + reims-ctl + reims-util stack
# into <repo>/runtime/reims-ctl and <repo>/cache/cargo/bin for WSML and AppImage packaging.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
UPSTREAM="$ROOT/upstream"
mkdir -p "$UPSTREAM" "$ROOT/runtime" "$ROOT/cache/cargo" "$ROOT/logs"

# The reims-vgpu commit WSML is tested against. Override with REIMS_VGPU_REF=<commit> to try another.
REIMS_VGPU_REF="${REIMS_VGPU_REF:-abc5591f05303feed659d4236edfdef15c03aec7}"

if [[ ! -d "$UPSTREAM/reims-vgpu/.git" ]]; then
    echo "[wsml-reims] Fetching steelbrain/reims-vgpu at $REIMS_VGPU_REF..."
    git init -q "$UPSTREAM/reims-vgpu"
    git -C "$UPSTREAM/reims-vgpu" remote add origin https://github.com/steelbrain/reims-vgpu.git
    git -C "$UPSTREAM/reims-vgpu" fetch -q --depth 1 origin "$REIMS_VGPU_REF"
    git -C "$UPSTREAM/reims-vgpu" checkout -q FETCH_HEAD
elif [[ "$(git -C "$UPSTREAM/reims-vgpu" rev-parse HEAD)" != "$REIMS_VGPU_REF" ]]; then
    echo "[wsml-reims] WARNING: upstream/reims-vgpu is at $(git -C "$UPSTREAM/reims-vgpu" rev-parse --short HEAD), not the tested $REIMS_VGPU_REF" >&2
fi

if [[ ! -f "$UPSTREAM/reims-vgpu/vendor/qemu/configure" ]]; then
    echo "[wsml-reims] Fetching vendor/qemu submodule..."
    git -C "$UPSTREAM/reims-vgpu" submodule update --init --depth 1 vendor/qemu || \
        git -C "$UPSTREAM/reims-vgpu" submodule update --init vendor/qemu
fi

# Ensure rustup's shims take precedence over mise/distro wrappers and honor rust-toolchain.toml
unset RUSTUP_TOOLCHAIN
export PATH="${CARGO_HOME:-$HOME/.cargo}/bin:$PATH"
export XDG_DATA_HOME="$ROOT/runtime"
export XDG_CACHE_HOME="$ROOT/cache"
export CARGO_INSTALL_ROOT="$ROOT/cache/cargo"
export REIMS_INSTALL_SKIP_HOST_CHECKS=1

echo "[wsml-reims] Building reims-vgpu (Vulkan), custom QEMU (KVM + reims-graphics-pci), reims-ctl, and reims-util..."
bash "$UPSTREAM/reims-vgpu/scripts/install-ctl.sh" --yes

# Copy prebuilt ROM / firmware assets so runtime/reims-ctl/prebuilt is self-contained for AppImage staging
mkdir -p "$ROOT/runtime/reims-ctl/prebuilt"
if [[ -d "$UPSTREAM/reims-vgpu/firmware/prebuilt" ]]; then
    cp -rf "$UPSTREAM/reims-vgpu/firmware/prebuilt/"* "$ROOT/runtime/reims-ctl/prebuilt/" 2>/dev/null || true
fi

echo "[wsml-reims] Verifying staged binaries..."
for f in \
    "$ROOT/cache/cargo/bin/reims-ctl" \
    "$ROOT/cache/cargo/bin/reims-util" \
    "$ROOT/runtime/reims-ctl/qemu/current/bin/qemu-system-x86_64" \
    "$ROOT/runtime/reims-ctl/qemu/current/bin/qemu-img" \
    "$ROOT/runtime/reims-ctl/qemu/current/bin/reims-vgpu-compile"; do
    if [[ ! -x "$f" ]]; then
        echo "[wsml-reims] ERROR: Expected executable missing: $f" >&2
        exit 1
    fi
done

echo "[wsml-reims] Running reims-ctl gpus & doctor..."
"$ROOT/cache/cargo/bin/reims-ctl" gpus || true
"$ROOT/cache/cargo/bin/reims-ctl" doctor || true
echo "[wsml-reims] SUCCESS: Upstream reims-vgpu + QEMU + reims-ctl staged cleanly."
