#!/usr/bin/env bash
# Renders the wsml-bin AUR package for a release and, with --push, commits it to the AUR.
#   packaging/aur/publish.sh <version> <sha256 of WSML-x86_64.AppImage> [--push]
# Without --push it only writes the package to a temp dir and prints its path, for review.
# Pushing needs an SSH key registered with the AUR for aur@aur.archlinux.org.
set -euo pipefail

VERSION="${1:?version, e.g. 0.3.0}"
SHA256="${2:?sha256 of the release AppImage}"
PUSH="${3:-}"
[[ "$VERSION" =~ ^[0-9]+(\.[0-9]+)*$ ]] || { echo "bad version: $VERSION" >&2; exit 2; }
[[ "$SHA256" =~ ^[0-9a-f]{64}$ ]] || { echo "bad sha256: $SHA256" >&2; exit 2; }

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
SRC="$HERE/wsml-bin/PKGBUILD"
DEPENDS="$(tr -s ' \n' ' ' < "$HERE/wsml-bin/depends.txt" | sed 's/^ //; s/ $//')"
WORK="$(mktemp -d)"
trap '[[ -n "$PUSH" ]] && rm -rf "$WORK"' EXIT

if [[ -n "$PUSH" ]]; then
    git clone -q ssh://aur@aur.archlinux.org/wsml-bin.git "$WORK/wsml-bin"
else
    mkdir -p "$WORK/wsml-bin"
fi
OUT="$WORK/wsml-bin"

sed -e "s/^pkgver=.*/pkgver=$VERSION/" \
    -e "s/^sha256sums=.*/sha256sums=('$SHA256')/" \
    -e "s/@DEPENDS@/$(printf '%s' "$DEPENDS" | sed "s/[^ ]*/'&'/g")/" \
    "$SRC" > "$OUT/PKGBUILD"

# .SRCINFO, in makepkg --printsrcinfo's layout (this runs where makepkg may not exist).
(
    set +u
    # shellcheck disable=SC1091
    source "$OUT/PKGBUILD"
    printf 'pkgbase = %s\n' "$pkgname"
    printf '\tpkgdesc = %s\n\tpkgver = %s\n\tpkgrel = %s\n\turl = %s\n' "$pkgdesc" "$pkgver" "$pkgrel" "$url"
    for v in "${arch[@]}"; do printf '\tarch = %s\n' "$v"; done
    for v in "${license[@]}"; do printf '\tlicense = %s\n' "$v"; done
    for v in "${depends[@]}"; do printf '\tdepends = %s\n' "$v"; done
    for v in "${provides[@]}"; do printf '\tprovides = %s\n' "$v"; done
    for v in "${conflicts[@]}"; do printf '\tconflicts = %s\n' "$v"; done
    for v in "${noextract[@]}"; do printf '\tnoextract = %s\n' "$v"; done
    for v in "${options[@]}"; do printf '\toptions = %s\n' "$v"; done
    for v in "${source[@]}"; do printf '\tsource = %s\n' "$v"; done
    for v in "${sha256sums[@]}"; do printf '\tsha256sums = %s\n' "$v"; done
    printf '\npkgname = %s\n' "$pkgname"
) > "$OUT/.SRCINFO"

if [[ -z "$PUSH" ]]; then
    echo "$OUT"
    exit 0
fi
[[ "$PUSH" == "--push" ]] || { echo "unknown option: $PUSH" >&2; exit 2; }
cd "$OUT"
git add PKGBUILD .SRCINFO
if git diff --cached --quiet; then
    echo "[aur] wsml-bin is already at $VERSION"
    exit 0
fi
git commit -q -m "Update to $VERSION"
git push -q origin HEAD:master
echo "[aur] Published wsml-bin $VERSION"
