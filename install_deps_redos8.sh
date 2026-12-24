#!/usr/bin/env bash
# Install dependencies needed to run ./build_redos8.sh on RED OS 8 (x86_64).
#
# Usage:
#   sudo bash ./install_deps_redos8.sh
#   # or, if already root:
#   bash ./install_deps_redos8.sh
#
# After installation, build with:
#   ./build_redos8.sh
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
    if command -v sudo >/dev/null 2>&1; then
        SUDO=(sudo)
    else
        echo "Run this script as root or install sudo first." >&2
        exit 1
    fi
else
    SUDO=()
fi

if [ -f /etc/os-release ]; then
    . /etc/os-release
    case "${VERSION_ID:-}" in
        8*) ;;
        *)
            echo "WARNING: this does not look like RED OS 8 (VERSION_ID='${VERSION_ID:-?}'). Continuing anyway." >&2
            ;;
    esac
fi

# Core build tools and Qt 6 development packages required by PatientBase.pro
# (QT += core gui sql widgets dbus) and by tools/build_common.sh (qmake, ldd,
# bundled QPSQL plugin, tar archive). Tesseract/Leptonica development headers
# (client/ocr.pri uses pkg-config); pkgconf provides the pkg-config binary.
PACKAGES=(
    gcc-c++
    make
    git
    tar
    gzip
    findutils
    binutils
    which
    pkgconf
    qt6-qtbase-devel
    qt6-qtbase-postgresql
    tesseract-devel
    leptonica-devel
    tesseract-langpack-rus
    tesseract-langpack-eng
)

echo "Installing RED OS 8 build dependencies..."
"${SUDO[@]}" dnf install -y "${PACKAGES[@]}"

echo
echo "Dependencies installed."
echo "Build with: ./build_redos8.sh"
