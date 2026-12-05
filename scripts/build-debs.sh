#!/usr/bin/env bash
set -euo pipefail
umask 022

if [[ $# -gt 1 || ${1:-} == --help ]]; then
    echo "Usage: bash scripts/build-debs.sh [output-directory]"
    exit "$(( $# > 1 ))"
fi

source_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
output_dir=${1:-"$source_dir/dist"}
mkdir -p -- "$output_dir"
output_dir=$(cd -- "$output_dir" && pwd)
build_dir=$(mktemp -d)
trap 'rm -rf -- "$build_dir"' EXIT

for tool in cmake cpack ninja dpkg-architecture dpkg-deb dpkg-shlibdeps; do
    command -v "$tool" >/dev/null || { echo "Missing required tool: $tool" >&2; exit 1; }
done

multiarch=$(dpkg-architecture -qDEB_HOST_MULTIARCH)
lib_dir="/usr/lib/$multiarch"
# Keep hand-installed OpenSSL headers/libraries in /usr/local out of the
# packages, even when the host compiler searches /usr/local/include first.
mkdir -p -- "$build_dir/system-include/openssl"
ln -s -- /usr/include/openssl/*.h "/usr/include/$multiarch/openssl/"*.h \
    "$build_dir/system-include/openssl/"

cmake -S "$source_dir" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
    -DOPENSSL_INCLUDE_DIR="$build_dir/system-include" \
    -DOPENSSL_CRYPTO_LIBRARY="$lib_dir/libcrypto.so" \
    -DLOGI_BIN_DIR="$build_dir/bin" -DBUILD_TESTING=OFF \
    -DLOGI_FLOW_INSTALL=OFF -DLOGI_FLOW_DEB=ON \
    -DLOGI_FLOW_BUILD_CLI=ON -DLOGI_FLOW_BUILD_UI=ON
cmake --build "$build_dir" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-2}"

cli_install="$build_dir;LogiFlowLinux;CLI;/"
cpack --config "$build_dir/CPackConfig.cmake" -B "$build_dir/cli-deb" \
    -D CPACK_DEBIAN_PACKAGE_NAME=logi-flow-cli \
    -D 'CPACK_PACKAGE_DESCRIPTION_SUMMARY=Unofficial Logitech Flow command-line tool and daemon for Linux' \
    -D CPACK_DEBIAN_PACKAGE_CONFLICTS=logi-flow-desktop \
    -D "CPACK_INSTALL_CMAKE_PROJECTS=$cli_install"

cpack --config "$build_dir/CPackConfig.cmake" -B "$build_dir/desktop-deb" \
    -D CPACK_DEBIAN_PACKAGE_NAME=logi-flow-desktop \
    -D 'CPACK_PACKAGE_DESCRIPTION_SUMMARY=Unofficial Logitech Flow desktop app and CLI for Linux' \
    -D CPACK_DEBIAN_PACKAGE_CONFLICTS=logi-flow-cli \
    -D 'CPACK_DEBIAN_PACKAGE_RECOMMENDS=qt6-wayland, libei1' \
    -D "CPACK_INSTALL_CMAKE_PROJECTS=$cli_install;$build_dir;LogiFlowLinux;Desktop;/"

cp -v -- "$build_dir"/{cli,desktop}-deb/*.deb "$output_dir/"
