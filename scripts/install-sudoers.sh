#!/bin/bash
# Install a narrowly scoped NOPASSWD sudoers fragment for linchkdsk testing.
# Run this ONCE with sudo:
#     sudo ./scripts/install-sudoers.sh
set -euo pipefail

[ "$(id -u)" -eq 0 ] || { echo "run with sudo"; exit 1; }
TARGET_USER="${SUDO_USER:-erik}"
REPO=$(readlink -f "$(dirname "$0")/..")
BIN="$REPO/build/linchkdsk"
[ -x "$BIN" ] || { echo "build first: $BIN missing"; exit 1; }

# Refuse to wrap a non-ELF target (e.g. a text file left by a previous bug).
if [ "$(head -c4 "$BIN" | od -An -tx1 | tr -d ' \n')" != "7f454c46" ]; then
    echo "REFUSING: $BIN is not an ELF binary"
    exit 1
fi

# Stable ASCII wrapper: sudo resolves symlinks before matching sudoers, so a
# symlink would be canonicalised to the real path and never match the rule.
# Remove first: a pre-existing symlink would make the redirection write
# *through* it and overwrite the target binary.
rm -f /usr/local/bin/linchkdsk
cat > /usr/local/bin/linchkdsk <<WRAPPER
#!/bin/sh
exec "$BIN" "\$@"
WRAPPER
chmod 755 /usr/local/bin/linchkdsk

cat > /etc/sudoers.d/linchkdsk <<SUDOERS
# linchkdsk test harness (loop/dm/ntfs tools only; no apt, no shell)
$TARGET_USER ALL=(root) NOPASSWD: \\
    /usr/sbin/losetup, \\
    /usr/sbin/dmsetup, \\
    /usr/sbin/mkfs.ntfs, \\
    /usr/sbin/blockdev, \\
    /usr/sbin/ntfscp, \\
    /usr/bin/ntfsfix, \\
    /usr/bin/ntfsinfo, \\
    /usr/bin/ntfscluster, \\
    /usr/bin/mount, \\
    /usr/bin/umount, \\
    /usr/local/bin/linchkdsk
SUDOERS
chmod 440 /etc/sudoers.d/linchkdsk

if visudo -cf /etc/sudoers.d/linchkdsk >/dev/null; then
    echo "installed /etc/sudoers.d/linchkdsk for user $TARGET_USER"
    echo "allowed binary: /usr/local/bin/linchkdsk (wrapper for $BIN)"
else
    echo "sudoers syntax error, removing fragment"
    rm -f /etc/sudoers.d/linchkdsk
    exit 1
fi
