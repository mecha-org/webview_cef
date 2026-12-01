#!/usr/bin/env bash
# Builds CEF 152.0.6 (Chromium 152.0.7977.83) for linux arm64 with the
# Mechanix OSR patches, cross-compiled on this x64 Ubuntu host.
#
# Stages (run in order; each can be re-run):
#   ./build-cef.sh deps    one-time: system packages (sudo), after "sync"
#   ./build-cef.sh sync    check out Chromium + CEF (long: ~1-3 h, ~60 GB)
#   ./build-cef.sh patch   apply patches/chromium/*.patch to Chromium and
#                          patches/cef/*.patch to CEF (from stock trees)
#   ./build-cef.sh build   compile libcef + minimal distribution (long)
#   ./build-cef.sh package release tarball for GitHub + its SHA-256
#
# The patches change no CEF API (stock API hashes), so apps built against the
# official CEF 152.0.6 headers run unchanged with this libcef.
#
# Output: $BUILD_ROOT/release/cef_binary_<CEF_RELEASE>_linuxarm64_minimal.tar.bz2
set -euo pipefail

BUILD_ROOT="${BUILD_ROOT:-$HOME/cef-src}"
CEF_BRANCH=7977
CEF_COMMIT=708dc140cbc3286826a8abef89dc23a44ff9ea72
# Release name of our build: bump the suffix whenever the patches change.
CEF_RELEASE="${CEF_RELEASE:-152.0.6-mecha.1}"
HERE="$(cd "$(dirname "$0")" && pwd)"
LOGS="$BUILD_ROOT/logs"
CEF_SRC="$BUILD_ROOT/chromium/src/cef"

export CEF_INSTALL_SYSROOT=arm64
export GN_DEFINES="is_official_build=true use_sysroot=true symbol_level=0 is_cfi=false use_thin_lto=false chrome_pgo_phase=0"

mkdir -p "$LOGS"
cd "$BUILD_ROOT"

# Stop before the system disk fills up (the build tree reaches ~120-150 GB).
need_space() {
  local avail_gb
  avail_gb=$(df --output=avail -BG "$BUILD_ROOT" | tail -1 | tr -dc 0-9)
  if [ "$avail_gb" -lt "$1" ]; then
    echo "only ${avail_gb} GB free under $BUILD_ROOT, need $1 GB; aborting" >&2
    exit 1
  fi
}

automate() {
  python3 "$BUILD_ROOT/automate-git.py" \
    --download-dir="$BUILD_ROOT" \
    --branch="$CEF_BRANCH" \
    --checkout="$CEF_COMMIT" \
    --arm64-build \
    --no-debug-build \
    --minimal-distrib-only \
    --build-target=cefsimple \
    --no-chromium-history \
    "$@"
}

case "${1:-}" in
  sync)
    if [ ! -f "$BUILD_ROOT/automate-git.py" ]; then
      curl -fL --max-time 60 -o "$BUILD_ROOT/automate-git.py" \
        "https://raw.githubusercontent.com/chromiumembedded/cef/$CEF_COMMIT/tools/automate/automate-git.py"
    fi
    need_space 150
    automate --no-build --no-distrib 2>&1 | tee "$LOGS/sync.log"
    ls "$BUILD_ROOT/chromium/src/build/linux/" | grep -i sysroot || true
    echo "sync done. Next: ./build-cef.sh deps (once), then ./build-cef.sh patch"
    ;;

  deps)
    # Chromium's own dependency installer; --arm adds the arm cross toolchain bits.
    sudo "$BUILD_ROOT/chromium/src/build/install-build-deps.sh" \
      --no-chromeos-fonts --no-nacl --arm
    ;;

  patch)
    # Our patches touch files that neither CEF nor its Chromium patches
    # change, so a non-empty status here means an earlier patch run.
    CHROMIUM_SRC="$BUILD_ROOT/chromium/src"
    for p in "$HERE"/patches/chromium/*.patch; do
      files=$(grep '^+++ b/' "$p" | cut -c7-)
      if [ -n "$(git -C "$CHROMIUM_SRC" status --porcelain -- $files)" ]; then
        echo "Chromium files of $(basename "$p") already modified; reset with: git -C $CHROMIUM_SRC checkout HEAD -- $files" >&2
        exit 1
      fi
    done
    if [ -n "$(git -C "$CEF_SRC" status --porcelain -- libcef include)" ]; then
      echo "CEF tree already has local changes; reset with: git -C $CEF_SRC checkout HEAD -- libcef include" >&2
      exit 1
    fi
    for p in "$HERE"/patches/chromium/*.patch; do
      echo "applying chromium/$(basename "$p")"
      git -C "$CHROMIUM_SRC" apply --whitespace=nowarn "$p"
    done
    for p in "$HERE"/patches/cef/*.patch; do
      echo "applying cef/$(basename "$p")"
      git -C "$CEF_SRC" apply --whitespace=nowarn "$p"
    done
    git -C "$CHROMIUM_SRC" status --short -- components/viz
    git -C "$CEF_SRC" status --short
    echo "patch done. Next: ./build-cef.sh build"
    ;;

  build)
    need_space 40
    automate --no-chromium-update --no-cef-update --no-depot-tools-update \
      --force-build --force-distrib 2>&1 | tee "$LOGS/build.log"
    ls -d "$CEF_SRC"/binary_distrib/*linuxarm64_minimal* 2>/dev/null
    ;;

  package)
    # GitHub release asset: the minimal distribution under our release name,
    # with Debug/ linked to Release/ (we build Release only; CEF's CMake looks
    # in Debug/ for debug app builds).
    src=$(ls -d "$CEF_SRC"/binary_distrib/cef_binary_*_linuxarm64_minimal | head -1)
    [ -d "$src" ] || { echo "no distribution; run ./build-cef.sh build" >&2; exit 1; }
    name="cef_binary_${CEF_RELEASE}_linuxarm64_minimal"
    out="$BUILD_ROOT/release"
    rm -rf "$out/$name" && mkdir -p "$out"
    cp -a "$src" "$out/$name"
    ln -s Release "$out/$name/Debug"
    {
      echo "release: $CEF_RELEASE"
      echo "base: $(basename "$src")"
      echo "patches:"
      (cd "$HERE/patches" && ls chromium/*.patch cef/*.patch | sed 's/^/  /')
    } > "$out/$name/MECHANIX_BUILD.txt"
    tar -C "$out" -cjf "$out/$name.tar.bz2" "$name"
    (cd "$out" && sha256sum "$name.tar.bz2" | tee "$name.tar.bz2.sha256")
    ls -la "$out/$name.tar.bz2"
    ;;

  *)
    sed -n '2,19p' "$HERE/$(basename "$0")"
    exit 1
    ;;
esac
