#!/bin/sh
# Fetch libntfs-3g development files without root privileges and build
# linchkdsk against them.
#
# Usage:  ./scripts/setup-local-deps.sh && ./scripts/build.sh
set -eu

PREFIX="${PREFIX:-$HOME/.local/linchkdsk-deps}"
WORK="${WORK:-/tmp/opencode/linchkdsk-deps}"
DEB_NAME="ntfs-3g-dev"

mkdir -p "$WORK" "$PREFIX"

cd "$WORK"
rm -f ./*.deb
apt-get download "$DEB_NAME"

DEB=$(ls "${DEB_NAME}"_*.deb | head -n1)
rm -rf extracted && mkdir extracted
dpkg-deb -x "$DEB" extracted

# Headers
mkdir -p "$PREFIX/include"
cp -a extracted/usr/include/ntfs-3g "$PREFIX/include/"

# Linkable shared library symlink (runtime .so.89 already installed)
mkdir -p "$PREFIX/lib"
ln -sf /lib/x86_64-linux-gnu/libntfs-3g.so.89 \
    "$PREFIX/lib/libntfs-3g.so"

# pkg-config file pointing at the local prefix
mkdir -p "$PREFIX/lib/pkgconfig"
cat > "$PREFIX/lib/pkgconfig/libntfs-3g.pc" <<EOF
prefix=$PREFIX
libdir=$PREFIX/lib
includedir=\${prefix}/include

Name: libntfs-3g
Description: NTFS-3G Read/Write Driver Library (local headers)
Version: 2022.10.3
Cflags: -I\${includedir}
Libs: -L\${libdir} -lntfs-3g -lpthread
EOF

echo "Dependencies ready in $PREFIX"
echo "Now run:"
echo "  PKG_CONFIG_PATH=$PREFIX/lib/pkgconfig cmake -S . -B build"
echo "  cmake --build build -j"
