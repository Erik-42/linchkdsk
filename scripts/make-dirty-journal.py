#!/usr/bin/env python3
"""Craft a synthetic dirty $LogFile restart page pair on an NTFS image.

Used by scripts/smoke-test.sh to exercise the journal detection path without
needing a real crashed Windows volume. The image must not be mounted.

The written page carries a valid NTFS multi-sector update sequence array, a
RESTART_AREA marked "not clean", and one in-use NTFS client; no log records
are written, which is fine for testing restart parsing/detection.
"""
import re
import struct
import subprocess
import sys

PAGE = 4096


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, check=True).stdout


def set_usa(page, usn):
    struct.pack_into("<HH", page, 4, 0x20, 9)          # usa_ofs, usa_count
    struct.pack_into("<H", page, 0x20, usn)
    arr = bytearray()
    for i in range(1, 9):
        tail = i * 512 - 2
        arr += page[tail:tail + 2]
        page[tail:tail + 2] = struct.pack("<H", usn)
    page[0x22:0x22 + 16] = arr


def restart_page(usn, file_size):
    p = bytearray(PAGE)
    struct.pack_into("<I", p, 0, 0x52545352)            # "RSTR"
    struct.pack_into("<I", p, 16, 4096)                 # system_page_size
    struct.pack_into("<I", p, 20, PAGE)                 # log_page_size
    struct.pack_into("<H", p, 24, 0x38)                 # restart_area_offset
    struct.pack_into("<h", p, 26, 1)
    struct.pack_into("<h", p, 28, 1)

    ra = 0x38
    struct.pack_into("<Q", p, ra + 0, 0x2040)           # current_lsn
    struct.pack_into("<HHHH", p, ra + 8, 1, 0xFFFF, 0, 0)  # clients/free/inuse/flags
    struct.pack_into("<I", p, ra + 16, 18)              # seq_number_bits
    struct.pack_into("<HH", p, ra + 20, 0x30 + 0xA0, 0x40)
    struct.pack_into("<q", p, ra + 24, file_size)
    struct.pack_into("<I", p, ra + 32, 0)
    struct.pack_into("<HH", p, ra + 36, 0x30, 0x40)
    struct.pack_into("<I", p, ra + 40, 1)

    cl = ra + 0x40
    struct.pack_into("<QQ", p, cl, 0x2000, 0x2000)      # oldest, restart lsn
    struct.pack_into("<HHH", p, cl + 16, 0xFFFF, 0xFFFF, 0)
    struct.pack_into("<I", p, cl + 28, 8)
    p[cl + 32:cl + 40] = "NTFS".encode("utf-16-le")

    set_usa(p, usn)
    return p


def record_page(file_offset, op, redo_data, target_lcn=None,
                target_attr=0, record_offset=0):
    """Record page (page 2) with one log record."""
    p = bytearray(PAGE)
    struct.pack_into("<I", p, 0, 0x44524352)        # "RCRD"
    struct.pack_into("<HH", p, 4, 0x28, 9)          # usa_ofs, usa_count
    struct.pack_into("<q", p, 8, file_offset)       # copy.file_offset
    struct.pack_into("<H", p, 20, 1)                # page_count

    rec = 0x40
    lcn_bytes = 8 if target_lcn is not None else 0
    data_base = 0x30 if target_lcn is not None else 0x28
    redo_off = 0x50 + lcn_bytes
    struct.pack_into("<Q", p, rec + 0x00, file_offset)   # this_lsn
    struct.pack_into("<I", p, rec + 0x18, redo_off + len(redo_data) - 0x30)
    struct.pack_into("<I", p, rec + 0x20, 1)             # LOG_STANDARD
    struct.pack_into("<H", p, rec + 0x30, op)            # redo op
    struct.pack_into("<H", p, rec + 0x34, redo_off - data_base)  # redo offset
    struct.pack_into("<H", p, rec + 0x36, len(redo_data))# redo length
    struct.pack_into("<H", p, rec + 0x3C, target_attr)   # target attribute
    struct.pack_into("<H", p, rec + 0x3E, 1 if target_lcn is not None else 0)
    struct.pack_into("<H", p, rec + 0x40, record_offset) # record offset
    if target_lcn is not None:
        struct.pack_into("<Q", p, rec + 0x50, target_lcn)
    p[rec + redo_off:rec + redo_off + len(redo_data)] = redo_data
    end_off = (rec + redo_off + len(redo_data) + 7) & ~7
    struct.pack_into("<H", p, 24, end_off)      # next_record_offset

    usn = 1
    struct.pack_into("<H", p, 0x28, usn)
    arr = bytearray()
    for i in range(1, 9):
        tail = i * 512 - 2
        arr += p[tail:tail + 2]
        p[tail:tail + 2] = struct.pack("<H", usn)
    p[0x2A:0x2A + 16] = arr
    return p


def append_record(p, off, lsn, tid, op, redo=b"", undo=b"",
                  target_lcn=None, target_attr=0, record_offset=0):
    lcn_bytes = 8 if target_lcn is not None else 0
    data_base = 0x30 if target_lcn is not None else 0x28
    redo_off = 0x50 + lcn_bytes
    undo_off = redo_off + len(redo)
    struct.pack_into("<Q", p, off + 0x00, lsn)
    struct.pack_into("<I", p, off + 0x18, undo_off + len(undo) - 0x30)
    struct.pack_into("<I", p, off + 0x20, 1)            # LOG_STANDARD
    struct.pack_into("<I", p, off + 0x24, tid)          # transaction_id
    struct.pack_into("<H", p, off + 0x30, op)
    struct.pack_into("<H", p, off + 0x34, (redo_off - data_base) if redo else 0)
    struct.pack_into("<H", p, off + 0x36, len(redo))
    struct.pack_into("<H", p, off + 0x38, (undo_off - data_base) if undo else 0)
    struct.pack_into("<H", p, off + 0x3A, len(undo))
    struct.pack_into("<H", p, off + 0x3C, target_attr)
    struct.pack_into("<H", p, off + 0x3E, 1 if target_lcn is not None else 0)
    struct.pack_into("<H", p, off + 0x40, record_offset)
    if target_lcn is not None:
        struct.pack_into("<Q", p, off + 0x50, target_lcn)
    p[off + redo_off:off + redo_off + len(redo)] = redo
    p[off + undo_off:off + undo_off + len(undo)] = undo
    end = off + undo_off + len(undo)
    return (end + 7) & ~7


def txn_page():
    """Committed patch + uncommitted patch with undo data."""
    p = bytearray(PAGE)
    struct.pack_into("<I", p, 0, 0x44524352)
    struct.pack_into("<HH", p, 4, 0x28, 9)
    struct.pack_into("<q", p, 8, 0x2000)
    struct.pack_into("<H", p, 20, 1)

    off = 0x40
    off = append_record(p, off, 0x2010, 1, 6, redo=bytes([0xAA]) * 64,
                        target_lcn=1000)
    off = append_record(p, off, 0x2020, 1, 24)           # CommitTransaction
    off = append_record(p, off, 0x2030, 2, 6, redo=bytes([0xBB]) * 64,
                        undo=bytes([0x00]) * 64, target_lcn=1001)
    struct.pack_into("<H", p, 24, off)          # next_record_offset

    struct.pack_into("<H", p, 0x28, 1)
    arr = bytearray()
    for i in range(1, 9):
        tail = i * 512 - 2
        arr += p[tail:tail + 2]
        p[tail:tail + 2] = struct.pack("<H", 1)
    p[0x2A:0x2A + 16] = arr
    return p


def main():
    argv = sys.argv[1:]
    mode = None
    lcn = None
    bits = None
    if "--redo" in argv:
        i = argv.index("--redo"); lcn = int(argv[i + 1], 0); mode = "value"
        del argv[i:i + 2]
    elif "--hotfix" in argv:
        i = argv.index("--hotfix"); lcn = int(argv[i + 1], 0); mode = "hotfix"
        del argv[i:i + 2]
    elif "--txn" in argv:
        mode = "txn"
        del argv[argv.index("--txn")]
    elif "--op" in argv:
        i = argv.index("--op")
        patch_op = int(argv[i + 1], 0); lcn = int(argv[i + 2], 0)
        mode = "op"
        del argv[i:i + 3]
    elif "--redo-bits" in argv:
        i = argv.index("--redo-bits")
        firstbit = int(argv[i + 1], 0); count = int(argv[i + 2], 0)
        action = argv[i + 3]
        mode = "bits"
        bits = (firstbit, count, action == "set")
        del argv[i:i + 4]

    if len(argv) != 1:
        print("usage: make-dirty-journal.py <image> "
              "[--redo LCN | --hotfix LCN | --txn | --op OP LCN | "
              "--redo-bits FIRST COUNT set|clear]",
              file=sys.stderr)
        return 2
    image = argv[0]

    out = run(["ntfscluster", "-I", "2", image])
    m = re.search(r"^\s*0\s+(\d+)\s+(\d+)\s*$", out, re.M)
    if not m:
        print("could not locate $LogFile runs", file=sys.stderr)
        return 1
    lcn_log, clusters = int(m.group(1)), int(m.group(2))
    file_size = clusters * 4096
    offset = lcn_log * 4096

    page = None
    if mode == "value":
        page = record_page(0x2000, 6, bytes([0xAB]) * 512, target_lcn=lcn)
    elif mode == "hotfix":
        page = record_page(0x2000, 21, bytes([0xCD]) * 512, target_lcn=lcn)
    elif mode == "txn":
        page = txn_page()
    elif mode == "op":
        page = record_page(0x2000, patch_op, bytes([0xEF]) * 128,
                           target_lcn=lcn)
    elif mode == "bits":
        firstbit, count, setbits = bits
        nbytes = (count + 7) // 8
        redo = struct.pack("<II", firstbit, count) + b"\xff" * nbytes
        op = 19 if setbits else 20
        page = record_page(0x2000, op, redo, target_attr=0xB0)

    with open(image, "r+b") as f:
        f.seek(offset)
        f.write(restart_page(1, file_size))
        f.seek(offset + PAGE)
        f.write(restart_page(2, file_size))
        if page is not None:
            f.seek(offset + 0x2000)
            f.write(page)
    print(f"dirty journal written at LCN {lcn_log} ({clusters} clusters)"
          + (f", mode {mode}" if page is not None else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
