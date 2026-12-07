#!/usr/bin/env bash
# Builds dist/WSML-x86_64.AppImage from a clean checkout inside an archlinux container.
# The release workflow runs this; to reproduce a release build locally (on a copy of the tree,
# since it writes upstream/, cache/, runtime/ and build/ as root):
#   docker run --rm -v "$PWD:/src" -w /src archlinux:latest bash packaging/ci/build-appimage-arch.sh
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."

pacman -Syu --noconfirm --needed \
    base-devel git sudo curl file cmake ninja pkgconf rustup \
    gtk3 gtk-vnc webkit2gtk-4.1 vulkan-headers vulkan-icd-loader wayland wayland-protocols \
    libxkbcommon libpng libpulse
git config --global --add safe.directory '*'
rustup default stable >/dev/null   # reims-vgpu's rust-toolchain.toml then picks its pinned nightly

bash packaging/build-reims-linux.sh
bash packaging/build-appimage.sh
