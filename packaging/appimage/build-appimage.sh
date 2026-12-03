#!/usr/bin/env bash
# Build a distro-independent PollyMC-Continued AppImage with linuxdeploy.
#
# The script is a recipe, not a packaged artifact: it builds the launcher from
# the working tree (the same source every other build uses), installs it into
# an AppDir, and lets linuxdeploy bundle the Qt runtime, plugins and
# dependencies into a single relocatable .AppImage.
#
# Usage (from the project root, on any x86_64 Linux with the build deps - see
# packaging/linux/build-anywhere.sh for installing them per distro):
#
#   packaging/appimage/build-appimage.sh [output.AppImage]
#
# Environment:
#   LINUXDEPLOY_VERSION  the linuxdeploy release to use
#                         (default: 1-alpha-20251107-1; verified to exist)
#   LINUXDEPLOY_QT_VERSION  the linuxdeploy qt plugin release
#                         (default: 1-alpha-20250213-1; verified to exist)
#   OUTPUT               (same as the positional argument, if set)
#
# onnxruntime is handled exactly like CI: the PyPI manylinux wheel provides
# the shared library, the NuGet package the C++ headers
# (scripts/fetch-onnxruntime.sh).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
OUT="${1:-${OUTPUT:-PollyMC-Continued-x86_64.AppImage}}"
LINUXDEPLOY_VERSION="${LINUXDEPLOY_VERSION:-1-alpha-20251107-1}"
LINUXDEPLOY_QT_VERSION="${LINUXDEPLOY_QT_VERSION:-1-alpha-20250213-1}"
ORT_VERSION="1.22.0"

command -v cmake >/dev/null || { echo "cmake is required" >&2; exit 1; }
command -v ninja >/dev/null || { echo "ninja is required (the AppImage recipe builds with it)" >&2; exit 1; }
command -v curl >/dev/null || { echo "curl is required (linuxdeploy and onnxruntime are fetched)" >&2; exit 1; }

BUILD="${ROOT}/build-appimage"
APPDIR="${BUILD}/AppDir"
rm -rf "${APPDIR}"
mkdir -p "${APPDIR}"

# ---------------------------------------------------------------------------
# 1. onnxruntime the way CI gets it (wheel .so + NuGet headers)
# ---------------------------------------------------------------------------
ORT_ROOT="${BUILD}/ort/onnxruntime-linux-x64-${ORT_VERSION}"
if [ ! -e "${ORT_ROOT}/lib/libonnxruntime.so" ]; then
    bash "${ROOT}/scripts/fetch-onnxruntime.sh" "${ORT_VERSION}" manylinux_2_27_x86_64 \
        "${ORT_ROOT}" "${ROOT}/thirdparty/onnxruntime/include"
fi

# ---------------------------------------------------------------------------
# 2. Configure and build; install into the AppDir
# ---------------------------------------------------------------------------
cd "${ROOT}"
cmake -S . -B "${BUILD}" -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_INSTALL_PREFIX="/usr" \
    -Donnxruntime_ROOT="${ORT_ROOT}"
cmake --build "${BUILD}" --parallel "$(nproc)"
DESTDIR="${APPDIR}" cmake --install "${BUILD}"

# The binary finds its bundled libraries through its $ORIGIN rpath: put
# libonnxruntime next to it (the same layout CI's portable builds use).
cp -d "${ORT_ROOT}"/lib/libonnxruntime.so* "${APPDIR}/usr/bin/"

# ---------------------------------------------------------------------------
# 3. linuxdeploy: bundle the runtime into the AppDir and the AppImage
# ---------------------------------------------------------------------------
LINUXDEPLOY="${BUILD}/linuxdeploy-x86_64.AppImage"
LINUXDEPLOY_QT="${BUILD}/linuxdeploy-plugin-qt-x86_64.AppImage"
if [ ! -x "${LINUXDEPLOY}" ]; then
    curl -fL --retry 3 -o "${LINUXDEPLOY}" \
        "https://github.com/linuxdeploy/linuxdeploy/releases/download/${LINUXDEPLOY_VERSION}/linuxdeploy-x86_64.AppImage"
    chmod +x "${LINUXDEPLOY}"
fi
if [ ! -x "${LINUXDEPLOY_QT}" ]; then
    curl -fL --retry 3 -o "${LINUXDEPLOY_QT}" \
        "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/${LINUXDEPLOY_QT_VERSION}/linuxdeploy-plugin-qt-x86_64.AppImage"
    chmod +x "${LINUXDEPLOY_QT}"
fi

# linuxdeploy needs the desktop file and the icon, both installed by cmake
# under share/applications and share/icons.
export OUTPUT="${OUT}"
export APPIMAGE_EXTRACT_AND_RUN=1   # works without FUSE (containers, sandboxes)
"${LINUXDEPLOY}" \
    --appdir "${APPDIR}" \
    --desktop-file "${APPDIR}/usr/share/applications/org.pollymc.PollyMC.desktop" \
    --icon-file "${APPDIR}/usr/share/icons/hicolor/256x256/apps/org.pollymc.PollyMC.png" \
    --plugin qt \
    --output appimage

echo
echo "AppImage written to: ${OUT}"
