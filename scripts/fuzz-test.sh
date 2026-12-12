#!/bin/bash
# Random-corruption smoke test: the tool must never crash.
set -u
BIN="${BIN:-$(dirname "$0")/../build/linchkdsk}"
BIN=$(readlink -f "$BIN")
WORK="${WORK:-/tmp/opencode/linchkdsk-fuzz}"
ITERS="${ITERS:-10}"
mkdir -p "$WORK"
cd "$WORK"
fail=0

for i in $(seq 1 "$ITERS"); do
    img="f$i.img"
    rm -f "$img"
    truncate -s 64M "$img"
    mkfs.ntfs -F -Q "$img" >/dev/null 2>&1
    echo "payload $i" > p.txt
    ntfscp "$img" p.txt /p.txt >/dev/null 2>&1

    # Corrupt 1-4 random bytes in the first 4 MiB (MFT/index area), or in the
    # $LogFile region when the image is larger.
    python3 - "$img" <<'PY'
import random, sys
p = sys.argv[1]
with open(p, 'r+b') as f:
    for _ in range(random.randint(1, 4)):
        off = random.randrange(0, 4 * 1024 * 1024)
        f.seek(off)
        b = f.read(1)
        if b:
            f.seek(off)
            f.write(bytes([b[0] ^ random.randint(1, 255)]))
PY

    cp "$img" "${img%.img}-fix.img"

    timeout 60 "$BIN" "$img" /scan >/dev/null 2>&1
    rc=$?
    if [ $rc -eq 124 ] || [ $rc -ge 128 ]; then
        echo "FAIL scan $i rc=$rc"; fail=$((fail+1)); continue
    fi

    timeout 60 "$BIN" "${img%.img}-fix.img" /f >/dev/null 2>&1
    rc=$?
    if [ $rc -eq 124 ] || [ $rc -ge 128 ]; then
        echo "FAIL fix $i rc=$rc"; fail=$((fail+1)); continue
    fi
    echo "ok $i (scan=$rc)"
done

echo "fuzz results: $((ITERS-fail))/$ITERS iterations without crash"
[ "$fail" -eq 0 ]
