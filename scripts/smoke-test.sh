#!/bin/bash
# Smoke tests for linchkdsk on throwaway NTFS images.
# Requires: mkfs.ntfs, ntfsfix, ntfsls, ntfscp (ntfs-3g package) and root-free
# operation (images are regular files).
set -eu

BIN="${BIN:-./build/linchkdsk}"
WORK="${WORK:-/tmp/opencode/linchkdsk-smoke}"
SIZE="${SIZE:-64M}"

command -v mkfs.ntfs >/dev/null || { echo "mkfs.ntfs missing"; exit 1; }
[ -x "$BIN" ] || { echo "binary not found: $BIN"; exit 1; }
BIN=$(readlink -f "$BIN")
export LINCHKDSK_BUILTIN_REPLAY=1
SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)

mkdir -p "$WORK"
cd "$WORK"

pass=0; fail=0
ok()   { echo "  PASS: $1"; pass=$((pass+1)); }
bad()  { echo "  FAIL: $1"; fail=$((fail+1)); }

new_image() {
    local img=$1
    rm -f "$img"
    truncate -s "$SIZE" "$img"
    mkfs.ntfs -F -Q "$img" >/dev/null 2>&1
}

echo "== 1. Healthy volume: /scan is read-only and reports no errors =="
new_image healthy.img
before=$(md5sum healthy.img | cut -d' ' -f1)
"$BIN" healthy.img /scan >/dev/null 2>&1 && ok "scan exit 0" || bad "scan exit != 0"
after=$(md5sum healthy.img | cut -d' ' -f1)
[ "$before" = "$after" ] && ok "scan did not modify the image" || bad "scan modified the image"

echo "== 2. Healthy volume with a file: /f keeps data intact =="
echo "linchkdsk smoke test" > payload.txt
ntfscp healthy.img payload.txt /payload.txt >/dev/null 2>&1
cp healthy.img fix.img
"$BIN" fix.img /f >/dev/null 2>&1 && ok "fix exit 0" || bad "fix exit != 0"
ntfsls fix.img 2>/dev/null | grep -q payload.txt && ok "payload still listed" || bad "payload lost"
ntfsfix -n fix.img >/dev/null 2>&1 && ok "volume still mounts/checks" || bad "volume damaged"

echo "== 3. Healthy volume: /r bad-sector scan does not damage it =="
cp healthy.img r.img
"$BIN" r.img /r >/dev/null 2>&1 && ok "r exit 0" || bad "r exit != 0"
ntfsfix -n r.img >/dev/null 2>&1 && ok "volume still checks" || bad "volume damaged by /r"

echo "== 4. Corrupted MFT record is detected read-only =="
cp healthy.img corrupt.img
# Locate payload.txt's MFT record, then corrupt its FILE magic.
FRS=$(ntfsinfo -F /payload.txt corrupt.img 2>/dev/null | \
      sed -n 's/.*Inode \([0-9][0-9]*\).*/\1/p' | head -n1)
[ -n "${FRS:-}" ] || { echo "could not locate payload inode"; exit 1; }
printf 'XXXX' | dd of=corrupt.img bs=1 seek=$((16384 + FRS*1024)) conv=notrunc status=none
before=$(md5sum corrupt.img | cut -d' ' -f1)
out=$("$BIN" corrupt.img /scan /v 2>&1 || true)
echo "$out" | grep -q "Invalid record magic" && ok "corruption detected" || bad "corruption not detected"
after=$(md5sum corrupt.img | cut -d' ' -f1)
[ "$before" = "$after" ] && ok "read-only scan left image untouched" || bad "read-only scan wrote to image"

echo "== 5. Corrupted MFT record is repaired by /f =="
cp corrupt.img repair.img
"$BIN" repair.img /f >/dev/null 2>&1 || true
ntfsfix -n repair.img >/dev/null 2>&1 && ok "volume still checks after repair" || bad "volume damaged by repair"

echo "== 6. Dirty \$LogFile is detected and left untouched by /f =="
cp healthy.img dirty.img
python3 "$SCRIPT_DIR/make-dirty-journal.py" dirty.img >/dev/null
before=$(md5sum dirty.img | cut -d' ' -f1)
set +e
out=$("$BIN" dirty.img /f /v 2>&1)
rc=$?
set -e
[ "$rc" -eq 2 ] && ok "/f exit 2 on dirty journal" || bad "/f exit $rc (expected 2)"
echo "$out" | grep -qE "journal replay (not enabled|not implemented)" \
    && ok "dirty journal reported" || bad "dirty journal not reported"
after=$(md5sum dirty.img | cut -d' ' -f1)
[ "$before" = "$after" ] && ok "dirty volume left untouched" || bad "dirty volume modified"

echo "== 7. --replay applies a validated \$LogFile redo write =="
cp healthy.img redo.img
python3 "$SCRIPT_DIR/make-dirty-journal.py" redo.img --redo 1000 >/dev/null
if [ "$(dd if=redo.img bs=1 skip=$((1000*4096)) count=1 status=none | od -An -tx1 | tr -d ' ')" = "00" ]; then
    ok "target cluster starts zeroed"
else
    bad "target cluster not zeroed"
fi
set +e
out=$("$BIN" redo.img /f --replay /v 2>&1)
rc=$?
set -e
echo "$out" | grep -q "Replay applied: 1 redo"     && ok "redo plan applied" || bad "redo plan not applied"
echo "$out" | grep -q "journal and volume marked clean"     && ok "dirty flags cleared" || bad "dirty flags not cleared"
[ "$rc" -eq 1 ] && ok "replay exit 1 (fixed)" || bad "replay exit $rc (expected 1)"
byte=$(dd if=redo.img bs=1 skip=$((1000*4096)) count=1 status=none | od -An -tx1 | tr -d ' ')
[ "$byte" = "ab" ] && ok "target cluster rewritten" || bad "target cluster = $byte"
"$BIN" redo.img /f >/dev/null 2>&1     && ok "second run exits 0 (journal clean)" || bad "second run failed"

echo "== 8. Without --replay, a dirty journal is never written =="
cp healthy.img noapply.img
python3 "$SCRIPT_DIR/make-dirty-journal.py" noapply.img --redo 1000 >/dev/null
before=$(md5sum noapply.img | cut -d' ' -f1)
"$BIN" noapply.img /f >/dev/null 2>&1 || true
byte=$(dd if=noapply.img bs=1 skip=$((1000*4096)) count=1 status=none | od -An -tx1 | tr -d ' ')
[ "$byte" = "00" ] && ok "no redo without --replay" || bad "unexpected write without --replay"
after=$(md5sum noapply.img | cut -d' ' -f1)
[ "$before" = "$after" ] && ok "image untouched without --replay" || bad "image modified"

echo "== 9. --replay applies a bitmap SetBits record =="
cp healthy.img bits.img
python3 "$SCRIPT_DIR/make-dirty-journal.py" bits.img --redo-bits 12000 8 set >/dev/null
byte=$(ntfscat -i 6 bits.img 2>/dev/null | dd bs=1 skip=1500 count=1 status=none | od -An -tx1 | tr -d ' ')
[ "$byte" = "00" ] && ok "bitmap byte starts clear" || bad "bitmap byte = $byte"
"$BIN" bits.img /f --replay >/dev/null 2>&1 || true
byte=$(ntfscat -i 6 bits.img 2>/dev/null | dd bs=1 skip=1500 count=1 status=none | od -An -tx1 | tr -d ' ')
[ "$byte" = "ff" ] && ok "bitmap bits set by replay" || bad "bitmap byte = $byte"

echo "== 10. --replay applies a HotFix record =="
cp healthy.img hotfix.img
python3 "$SCRIPT_DIR/make-dirty-journal.py" hotfix.img --hotfix 1000 >/dev/null
"$BIN" hotfix.img /f --replay >/dev/null 2>&1 || true
byte=$(dd if=hotfix.img bs=1 skip=$((1000*4096)) count=1 status=none | od -An -tx1 | tr -d ' ')
[ "$byte" = "cd" ] && ok "hotfix record written" || bad "hotfix byte = $byte"

echo "== 11. --replay applies a generic patch record (UpdateMappingPairs) =="
cp healthy.img patch.img
python3 "$SCRIPT_DIR/make-dirty-journal.py" patch.img --op 7 1000 >/dev/null
"$BIN" patch.img /f --replay >/dev/null 2>&1 || true
byte=$(dd if=patch.img bs=1 skip=$((1000*4096)) count=1 status=none | od -An -tx1 | tr -d ' ')
[ "$byte" = "ef" ] && ok "patch op applied" || bad "patch byte = $byte"

echo "== 12. --replay honours commit state (redo committed, undo uncommitted) =="
cp healthy.img txn.img
python3 "$SCRIPT_DIR/make-dirty-journal.py" txn.img --txn >/dev/null
"$BIN" txn.img /f --replay >/dev/null 2>&1 || true
b1000=$(dd if=txn.img bs=1 skip=$((1000*4096)) count=1 status=none | od -An -tx1 | tr -d ' ')
b1001=$(dd if=txn.img bs=1 skip=$((1001*4096)) count=1 status=none | od -An -tx1 | tr -d ' ')
[ "$b1000" = "aa" ] && ok "committed patch kept" || bad "committed byte = $b1000"
[ "$b1001" = "00" ] && ok "uncommitted patch undone" || bad "uncommitted byte = $b1001"

echo "== 13. Orphan recovery into \\found.000 =="
cp healthy.img orph.img
"$BIN" --orphan-test orph.img /payload.txt >/dev/null 2>&1
"$BIN" orph.img /f >/dev/null 2>&1 || true
ntfsls orph.img 2>/dev/null | grep -q "found.000" && ok "found.000 created" || bad "found.000 missing"
ntfsls -p /found.000 orph.img 2>/dev/null | grep -q "payload.txt" \
    && ok "orphan relinked" || bad "orphan not relinked"
ntfscat orph.img /found.000/payload.txt 2>/dev/null | grep -q "linchkdsk smoke test" \
    && ok "orphan data readable" || bad "orphan data unreadable"
ntfsfix -n orph.img >/dev/null 2>&1 && ok "volume consistent" || bad "volume damaged"

echo "== 14. Dangling index entry removed after MFT neutralization =="
cp healthy.img dangling.img
FRS=$(ntfsinfo -F /payload.txt dangling.img 2>/dev/null | sed -n 's/.*Inode \([0-9][0-9]*\).*/\1/p' | head -n1)
printf 'XXXX' | dd of=dangling.img bs=1 seek=$((16384 + FRS*1024)) conv=notrunc status=none
"$BIN" dangling.img /f >/dev/null 2>&1 || true
ntfsls dangling.img 2>/dev/null | grep -q "payload.txt" \
    && bad "dangling entry still listed" || ok "dangling entry removed"
ntfsfix -n dangling.img >/dev/null 2>&1 && ok "volume consistent" || bad "volume damaged"

echo "== 15. Bad-cluster relocation moves data and keeps it readable =="
cp healthy.img reloc.img
head -c 8192 /dev/urandom > reloc.bin
ntfscp reloc.img reloc.bin /reloc.bin >/dev/null 2>&1
LCN=$(ntfscluster -F /reloc.bin reloc.img 2>/dev/null | awk '$1 ~ /^[0-9]+$/ && NF==3 {print $2; exit}')
if [ -n "${LCN:-}" ]; then
    "$BIN" --relocate reloc.img "$LCN" >/dev/null 2>&1 \
        && ok "relocation returned success" || bad "relocation failed"
    ntfscat reloc.img /reloc.bin 2>/dev/null | cmp -s - reloc.bin \
        && ok "file data intact after relocation" || bad "data changed"
    NEW=$(ntfscluster -F /reloc.bin reloc.img 2>/dev/null | awk '$1 ~ /^[0-9]+$/ && NF==3 {print $2}')
    [ "$NEW" != "$LCN" ] && ok "runlist repointed" || bad "runlist unchanged"
    ntfsfix -n reloc.img >/dev/null 2>&1 && ok "volume consistent" || bad "volume damaged"
else
    bad "could not locate payload cluster"
fi

echo "== 16. Directory re-indexing from the MFT restores lost entries =="
cp healthy.img reindex.img
head -c 4096 /dev/urandom > reindex.bin
ntfscp reindex.img reindex.bin /reindex.bin >/dev/null 2>&1
"$BIN" --orphan-test reindex.img /reindex.bin >/dev/null 2>&1
ntfsls reindex.img 2>/dev/null | grep -q reindex.bin && bad "entry not unlinked" || ok "entry unlinked"
"$BIN" --reindex reindex.img 5 >/dev/null 2>&1 \
    && ok "reindex returned success" || bad "reindex failed"
ntfsls reindex.img 2>/dev/null | grep -q reindex.bin && ok "entry restored" || bad "entry not restored"
ntfscat reindex.img /reindex.bin 2>/dev/null | cmp -s - reindex.bin \
    && ok "data intact after reindex" || bad "data changed"
ntfsfix -n reindex.img >/dev/null 2>&1 && ok "volume consistent" || bad "volume damaged"

echo
echo "Results: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
