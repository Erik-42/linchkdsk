#!/bin/bash
# Validate linchkdsk /scan and /r against a simulated bad sector.
#
# Requires passwordless sudo for:
#   /usr/sbin/losetup /usr/sbin/dmsetup /usr/sbin/mkfs.ntfs /usr/sbin/blockdev
#   /usr/bin/ntfscluster /usr/sbin/ntfscp /usr/bin/ntfsfix
#   /usr/bin/ntfsinfo
#   <repo>/build/linchkdsk
#
# The test never touches a real disk: it works on a loop device backed by a
# regular file in /tmp/opencode. A device-mapper table maps one sector to the
# "error" target so reads of the cluster that contains it fail with EIO.
set -euo pipefail

if [ -z "${BIN:-}" ]; then
    if [ -x /usr/local/bin/linchkdsk ]; then
        BIN=/usr/local/bin/linchkdsk
    else
        BIN=$(dirname "$0")/../build/linchkdsk
    fi
fi
BIN=$(readlink -f "$BIN")
WORK="${WORK:-/tmp/opencode/dm-bad-sector}"
IMG="$WORK/ntfs.img"
DM_NAME="${DM_NAME:-linchkdsk-bad}"
PAYLOAD="$WORK/payload.bin"

SUDO=""
if [ "$(id -u)" -ne 0 ]; then SUDO="sudo"; fi

cleanup() {
    [ "${DM_GONE:-0}" = "1" ] || $SUDO dmsetup remove "$DM_NAME" 2>/dev/null || true
    if [ -n "${LOOP:-}" ]; then $SUDO losetup -d "$LOOP" 2>/dev/null || true; fi
}
trap cleanup EXIT

say() { printf '\n== %s ==\n' "$*"; }

[ -x "$BIN" ] || { echo "binary not found: $BIN"; exit 1; }

mkdir -p "$WORK"
rm -f "$IMG"
truncate -s 128M "$IMG"
$SUDO mkfs.ntfs -F -Q -L DMTEST "$IMG" >/dev/null 2>&1

# 10 KiB payload => at least 3 clusters; we will poison its second cluster.
head -c 10240 /dev/urandom > "$PAYLOAD"

LOOP=$($SUDO losetup --find --show --sector-size 512 "$IMG")
echo "loop device: $LOOP"
$SUDO ntfscp "$LOOP" "$PAYLOAD" /payload.bin >/dev/null 2>&1

SS=$($SUDO blockdev --getss "$LOOP")
CS=$($SUDO ntfsinfo -m "$LOOP" 2>/dev/null | \
     awk -F: '/Cluster Size/ {gsub(/[^0-9]/,"",$2); print $2; exit}')
[ -n "${CS:-}" ] && [ "$CS" -gt 0 ] || CS=4096
SPC=$((CS / SS))
echo "sector size=$SS cluster size=$CS ($SPC sectors/cluster)"

# ntfscluster -F prints a table:  VCN  LCN  Length  (3 columns).
mapfile -t LCNS < <($SUDO ntfscluster -F /payload.bin "$LOOP" 2>/dev/null | \
                    awk '$1 ~ /^[0-9]+$/ && NF == 3 { for (i = 0; i < $3; i++) print $2 + i }')
if [ "${#LCNS[@]}" -lt 2 ]; then
    echo "could not locate payload clusters (got ${#LCNS[@]})"
    exit 1
fi
BAD_LCN=${LCNS[1]}
BAD_SECTOR=$((BAD_LCN * SPC))
echo "payload LCNs: ${LCNS[*]}"
echo "poisoning LCN $BAD_LCN (sector $BAD_SECTOR)"

TOTAL=$($SUDO blockdev --getsz "$LOOP")
{
    [ "$BAD_SECTOR" -gt 0 ] && echo "0 $BAD_SECTOR linear $LOOP 0"
    echo "$BAD_SECTOR 1 error"
    REST=$((TOTAL - BAD_SECTOR - 1))
    [ "$REST" -gt 0 ] && echo "$((BAD_SECTOR + 1)) $REST linear $LOOP $((BAD_SECTOR + 1))"
} | $SUDO dmsetup create "$DM_NAME"

DM="/dev/mapper/$DM_NAME"
echo "dm device: $DM"
$SUDO blockdev --setra 0 "$DM" 2>/dev/null || true

# udisks2 may auto-mount a freshly created block device. A mounted NTFS
# volume must never be repaired, and ntfsfix refuses to check it.
for _ in 1 2 3 4 5; do
    if grep -q " $DM " /proc/mounts 2>/dev/null; then
        $SUDO umount "$DM" 2>/dev/null || true
        sleep 0.3
    else
        break
    fi
done
if grep -q " $DM " /proc/mounts 2>/dev/null; then
    echo "FAIL: $DM is still mounted, aborting"
    exit 1
fi

say "A. read-only /scan must exit 0 and not write"
HASH_BEFORE=$(sha256sum "$IMG" | cut -d' ' -f1)
set +e
OUT=$($SUDO "$BIN" "$DM" /scan /v 2>&1)
RC=$?
set -e
[ "$RC" -eq 0 ] && echo "  PASS: /scan exit 0" \
    || { echo "  FAIL: /scan exit $RC"; echo "$OUT" | tail -20; }
HASH_AFTER=$(sha256sum "$IMG" | cut -d' ' -f1)
[ "$HASH_BEFORE" = "$HASH_AFTER" ] \
    && echo "  PASS: /scan left the image untouched" \
    || echo "  FAIL: /scan modified the image"

say "B. /r must detect the bad cluster and mark it allocated"
set +e
OUT=$($SUDO "$BIN" "$DM" /r /v 2>&1)
RC=$?
set -e
echo "$OUT" | grep -qiE "bad cluster|Bad cluster detected|unreadable" \
    && echo "  PASS: bad cluster detected by /r" \
    || { echo "  FAIL: /r did not report the bad cluster"; echo "$OUT" | tail -30; }
echo "$OUT" | grep -qi "recorded as allocated" \
    && echo "  PASS: cluster recorded in \$Bitmap" \
    || echo "  NOTE: no bitmap-write message (check summary)"

if $SUDO "$BIN" --raw-info "$LOOP" 2>/dev/null | grep -q "lcn=$BAD_LCN "; then
    echo "  PASS: \$BadClus runlist contains LCN $BAD_LCN"
else
    echo "  FAIL: \$BadClus does not map LCN $BAD_LCN"
fi

say "C. volume must still be consistent on the backing file"
# Detach the dm mapping first so nothing can auto-mount it during the check.
$SUDO dmsetup remove "$DM_NAME" 2>/dev/null || true
DM_GONE=1
if $SUDO -n /usr/bin/ntfsfix -V >/dev/null 2>&1; then
    $SUDO ntfsfix -n "$LOOP" >/dev/null 2>&1 \
        && echo "  PASS: ntfsfix still accepts the volume" \
        || echo "  FAIL: volume damaged"
else
    echo "  SKIP: ntfsfix not permitted by sudoers, using linchkdsk /scan instead"
    $SUDO -n "$BIN" "$LOOP" /scan >/dev/null 2>&1 \
        && echo "  PASS: linchkdsk /scan accepts the volume" \
        || echo "  FAIL: volume damaged"
fi

say "D. summary of the /r run"
echo "$OUT" | tail -14

say "cleanup"
[ "${DM_GONE:-0}" = "1" ] || { $SUDO dmsetup remove "$DM_NAME" && echo "  dm removed"; }
$SUDO losetup -d "$LOOP" && echo "  loop detached"
LOOP=""
