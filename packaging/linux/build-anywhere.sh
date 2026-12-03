#!/usr/bin/env bash
# Build PollyMC-Continued on any Linux distro: installs the build dependencies
# through whatever package manager is present (apt, dnf, pacman, zypper, apk,
# xbps, emerge, nix), falls back to a plain "Qt6 + cmake" path when none of
# them is, then configures and builds the launcher.
#
# Usage (from anywhere; the script locates the project root itself):
#
#   packaging/linux/build-anywhere.sh            # install deps + build
#   packaging/linux/build-anywhere.sh --no-deps   # skip the dependency install
#   packaging/linux/build-anywhere.sh --nix      # NixOS: use the flake (hermetic)
#
# Notes:
#  - onnxruntime: few distros package it. When the system has no onnxruntime,
#    the build uses the project's own scripts/fetch-onnxruntime.sh (the PyPI
#    manylinux wheel's shared library + the NuGet package's headers) exactly
#    like CI does - no invented binaries anywhere.
#  - the package name matrix below reflects the packages as of December 2026;
#    a name that a distro renamed makes the per-package pass report it and the
#    cmake configure step then names what is actually missing.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD="${ROOT}/build"
ORT_VERSION="1.22.0"
MODE="${1:-}"

say() { printf '\n==> %s\n' "$*"; }
have() { command -v "$1" >/dev/null 2>&1; }

# The shared dependency matrix. Each line: a space-separated list of package
# names for one dependency (the first existing name wins, so renames across
# releases stay covered).
APT_PACKAGES=(
    build-essential git cmake ninja-build extra-cmake-modules pkg-config
    qt6-base-dev qt6-5compat-dev qt6-networkauth-dev qt6-svg-dev
    qt6-websockets-dev qt6-imageformats-dev qt6-tools-dev
    libcmark-dev libarchive-dev libqrencode-dev tomlplusplus-dev
    libgamemode-dev zlib1g-dev
)
DNF_PACKAGES=(
    gcc-c++ git cmake ninja-build extra-cmake-modules
    qt6-qtbase-devel qt6-qt5compat-devel qt6-qtnetworkauth-devel
    qt6-qtsvg-devel qt6-qtwebsockets-devel qt6-qtimageformats-devel
    qt6-qttools-devel cmark-devel libarchive-devel qrencode-devel
    tomlplusplus-devel gamemode-devel zlib-devel
)
PACMAN_PACKAGES=(
    base-devel git cmake ninja extra-cmake-modules
    qt6-base qt6-5compat qt6-networkauth qt6-svg qt6-websockets
    qt6-imageformats qt6-tools cmark libarchive qrencode tomlplusplus
    gamemode zlib
)
ZYPPER_PACKAGES=(
    gcc-c++ git cmake ninja extra-cmake-modules
    qt6-base-devel qt6-5compat-devel qt6-networkauth-devel qt6-svg-devel
    qt6-qtwebsockets-devel qt6-imageformats-devel qt6-qttools-devel
    cmark-devel libarchive-devel qrencode-devel tomlplusplus-devel
    gamemode-devel zlib-devel
)
APK_PACKAGES=(
    build-base git cmake samurai extra-cmake-modules
    qt6-qtbase-dev qt6-qt5compat-dev qt6-qtnetworkauth-dev qt6-qtsvg-dev
    qt6-qtwebsockets-dev qt6-qtimageformats-dev qt6-qttools-dev
    cmark-dev libarchive-dev qrencode-dev tomlplusplus-dev gamemode-dev
    zlib-dev
)
XBPS_PACKAGES=(
    base-devel git cmake ninja extra-cmake-modules
    qt6-base-devel qt6-5compat-devel qt6-networkauth-devel qt6-svg-devel
    qt6-qtwebsockets-devel qt6-qtimageformats-devel qt6-qttools-devel
    cmark-devel libarchive-devel libqrencode-devel tomlplusplus-devel
    gamemode-devel zlib-devel
)
EMERGE_PACKAGES=(
    dev-build/cmake dev-build/ninja dev-vcs/git dev-util/extra-cmake-modules
    dev-qt/qtbase dev-qt/qt5compat dev-qt/qtnetworkauth dev-qt/qtsvg
    dev-qt/qtwebsockets dev-qt/qtimageformats dev-qt/qttools
    app-text/cmark dev-libs/libarchive media-gfx/qrencode dev-cpp/tomlplusplus
    games-util/gamemode sys-libs/zlib
)

# install_one <pm> <pkg>: install a single package, reporting failures so a
# single renamed package never aborts the whole run silently.
install_one() {
    case "$1" in
        apt)    sudo apt-get install -y "$2" >/dev/null 2>&1 || echo "  !! apt could not install '$2'" >&2 ;;
        dnf)    sudo dnf install -y "$2" >/dev/null 2>&1 || echo "  !! dnf could not install '$2'" >&2 ;;
        pacman) sudo pacman -S --needed --noconfirm "$2" >/dev/null 2>&1 || echo "  !! pacman could not install '$2'" >&2 ;;
        zypper) sudo zypper -n in "$2" >/dev/null 2>&1 || echo "  !! zypper could not install '$2'" >&2 ;;
        apk)    sudo apk add "$2" >/dev/null 2>&1 || echo "  !! apk could not install '$2'" >&2 ;;
        xbps)   sudo xbps-install -y "$2" >/dev/null 2>&1 || echo "  !! xbps could not install '$2'" >&2 ;;
        emerge) sudo emerge --noreplace --quiet "$2" >/dev/null 2>&1 || echo "  !! emerge could not install '$2'" >&2 ;;
    esac
}

install_all() {
    local pm="$1"; shift
    local pkgs=("$@")
    say "Installing build dependencies with ${pm} (this asks for your password)..."
    local failed=0
    case "$pm" in
        apt)
            sudo apt-get update -qq >/dev/null 2>&1 || true
            sudo apt-get install -y "${pkgs[@]}" >/dev/null 2>&1 || failed=1 ;;
        dnf)
            sudo dnf install -y "${pkgs[@]}" >/dev/null 2>&1 || failed=1 ;;
        pacman)
            sudo pacman -S --needed --noconfirm "${pkgs[@]}" >/dev/null 2>&1 || failed=1 ;;
        zypper)
            sudo zypper -n in "${pkgs[@]}" >/dev/null 2>&1 || failed=1 ;;
        apk)
            sudo apk add "${pkgs[@]}" >/dev/null 2>&1 || failed=1 ;;
        xbps)
            sudo xbps-install -Sy "${pkgs[@]}" >/dev/null 2>&1 || failed=1 ;;
        emerge)
            sudo emerge --noreplace --quiet "${pkgs[@]}" >/dev/null 2>&1 || failed=1 ;;
    esac
    if [ "${failed}" -ne 0 ]; then
        # Batch failed (often one renamed package): go per-package and report.
        say "The batch install failed - retrying package by package to report what is missing:"
        local pkg
        for pkg in "${pkgs[@]}"; do
            install_one "$pm" "$pkg"
        done
        return 0
    fi
    return 0
}

detect_pm() {
    have apt-get   && { echo apt;    return; }
    have dnf      && { echo dnf;    return; }
    have pacman   && { echo pacman; return; }
    have zypper   && { echo zypper; return; }
    have apk      && { echo apk;    return; }
    have xbps-install && { echo xbps; return; }
    have emerge   && { echo emerge; return; }
    have nix      && { echo nix;    return; }
    echo none
}

# ---------------------------------------------------------------------------
# 0. NixOS / nix: the flake is the distro-native packaging (hermetic build)
# ---------------------------------------------------------------------------
if [ "$MODE" = "--nix" ]; then
    say "Building through the flake (nix build .#pollymc)..."
    cd "${ROOT}"
    nix build .#pollymc --print-out-paths
    exit 0
fi

# ---------------------------------------------------------------------------
# 1. Dependencies
# ---------------------------------------------------------------------------
PM="$(detect_pm)"
if [ "$MODE" = "--no-deps" ]; then
    say "Skipping the dependency install (--no-deps)."
else
    case "$PM" in
        apt)    install_all apt    "${APT_PACKAGES[@]}" ;;
        dnf)    install_all dnf    "${DNF_PACKAGES[@]}" ;;
        pacman) install_all pacman "${PACMAN_PACKAGES[@]}" ;;
        zypper) install_all zypper "${ZYPPER_PACKAGES[@]}" ;;
        apk)    install_all apk    "${APK_PACKAGES[@]}" ;;
        xbps)   install_all xbps   "${XBPS_PACKAGES[@]}" ;;
        emerge) install_all emerge "${EMERGE_PACKAGES[@]}" ;;
        nix)
            say "Nix detected: building through the flake (hermetic, no system packages needed)."
            say "  (plain system builds also work: ${0##*/} --no-deps inside a nix develop shell)"
            cd "${ROOT}"
            nix build .#pollymc --print-out-paths
            exit 0
            ;;
        none)
            say "No supported package manager found."
            say "Plain fallback: relying on whatever Qt6 + cmake is already on this system."
            say "Needed: cmake >= 3.21, Ninja, extra-cmake-modules, Qt6 (base, 5compat,"
            say "networkauth, svg, websockets, imageformats, tools), cmark, libarchive,"
            say "libqrencode, tomlplusplus, gamemode, zlib; onnxruntime is fetched below."
            for tool in cmake ninja qmake6; do
                have "$tool" || { echo "  !! '$tool' not found - install it, then re-run" >&2; exit 1; }
            done
            pkg-config --exists gamemode 2>/dev/null \
                || { echo "  !! pkg-config cannot find gamemode (the launcher hard-requires it on Linux)" >&2; exit 1; }
            ;;
    esac
fi

# ---------------------------------------------------------------------------
# 2. The libnbtplusplus submodule (nothing of a git clone travels with the zip)
# ---------------------------------------------------------------------------
cd "${ROOT}"
if [ ! -e libraries/libnbtplusplus/CMakeLists.txt ] && [ ! -e libraries/libnbtplusplus/.git ]; then
    say "Fetching the libnbtplusplus submodule..."
    if have git; then
        git submodule update --init --recursive 2>/dev/null \
            || { echo "  !! git submodule update failed (not a git checkout?)" >&2; }
    else
        echo "  !! git missing and the libnbtplusplus submodule is absent" >&2
        exit 1
    fi
fi

# ---------------------------------------------------------------------------
# 3. onnxruntime: system package if present, the CI-proven fetch otherwise
# ---------------------------------------------------------------------------
ORT_ARGS=()
if pkg-config --exists libonnxruntime 2>/dev/null; then
    say "onnxruntime: using the system package."
elif [ -e /usr/include/onnxruntime_cxx_api.h ] || [ -e /usr/include/onnxruntime/onnxruntime_cxx_api.h ]; then
    say "onnxruntime: using the system headers."
else
    say "onnxruntime: no system package - fetching the pinned wheel build (like CI)."
    ORT_ROOT="${BUILD}/thirdparty/ort/onnxruntime-linux-x64-${ORT_VERSION}"
    bash "${ROOT}/scripts/fetch-onnxruntime.sh" "${ORT_VERSION}" manylinux_2_27_x86_64 \
        "${ORT_ROOT}" "${ROOT}/thirdparty/onnxruntime/include"
    ORT_ARGS=(-Donnxruntime_ROOT="${ORT_ROOT}")
fi

# ---------------------------------------------------------------------------
# 4. Configure and build
# ---------------------------------------------------------------------------
say "Configuring..."
if have ninja; then GENERATOR=(-G Ninja); else GENERATOR=(); fi
cmake -S "${ROOT}" -B "${BUILD}" "${GENERATOR[@]}" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    "${ORT_ARGS[@]}"

say "Building ($(nproc) jobs)..."
cmake --build "${BUILD}" --parallel "$(nproc)"

say "Done. The launcher binary is ${BUILD}/launcher/pollymc"
say "(run it from there, or install with: cmake --install ${BUILD} --prefix /your/prefix)"
