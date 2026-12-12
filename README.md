# linchkdsk

**Check and repair NTFS volumes from Linux, following the same repair pipeline as Windows `chkdsk`.**

`linchkdsk` verifies and repairs NTFS filesystems on Linux. It is not a
wrapper around `ntfsfix`: it reimplements the check and repair stages of
Windows `chkdsk` and works directly on the volume, whether it is mounted or
not.

It can detect and repair:

- corrupt file records and `$MFTMirr` mismatches
- broken directory indexes (dangling or missing entries)
- inconsistent security descriptors
- bad clusters (marked as bad, file data relocated to healthy clusters)
- orphaned files, recovered into `\found.NNN`
- a dirty journal (`$LogFile`) left by a crash

**Safety first.** Anything that cannot be proven correct is refused instead
of written. `/scan` never writes. Repairs (`/f`, `/r`) never run on a
mounted read-write volume unless `/x` is given.

## Requirements

- Linux with root access (`sudo`) to the block device
- `libntfs-3g` (linked at runtime)
- `ntfsrecover` (from the ntfs-3g package) for `--replay` and `--undo`

## Installation

### Distribution packages

Packages for Debian/Ubuntu (`.deb`), Fedora/openSUSE (`.rpm`) and Arch Linux
(`.pkg.tar.zst`) are available on the
[GitHub releases page](https://github.com/Erik-42/linchkdsk/releases):

```bash
sudo apt install ./linchkdsk_1.0.0_amd64.deb            # Debian/Ubuntu
sudo dnf install ./linchkdsk-1.0.0-*.rpm                  # Fedora/openSUSE
sudo pacman -U ./linchkdsk-1.0.0-1-x86_64.pkg.tar.zst    # Arch
```

Each package installs the `linchkdsk` binary in the system `PATH`, the man
page (`man linchkdsk`), bash completion and the documentation.

### From source

Dependencies: `cmake`, a C11 compiler and the `libntfs-3g` development
headers.

```bash
# Debian/Ubuntu
sudo apt-get install -y libntfs-3g-dev build-essential cmake

git clone https://github.com/Erik-42/linchkdsk.git
cd linchkdsk
cmake -S . -B build
cmake --build build -j"$(nproc)"
sudo cmake --install build        # optional: install system-wide
```

Without the `libntfs-3g` headers the build falls back to a stub mode: unit
tests run, but no volume can be opened.

## Quick start

```bash
# Always start with a read-only check
sudo linchkdsk /dev/sdX1 /scan /v

# Standard repair (volume must be unmounted, or use /x)
sudo linchkdsk /dev/sdX1 /f

# Repair + bad-sector scan and data relocation
sudo linchkdsk /dev/sdX1 /r

# Force dismount, then repair
sudo linchkdsk /dev/sdX1 /f /x

# Replay a dirty journal after a crash, then repair
sudo linchkdsk /dev/sdX1 /f --replay

# Undo the last repair
sudo linchkdsk /dev/sdX1 /f --undo 1

# Inspect a volume without mounting it
sudo linchkdsk --raw-info /dev/sdX1
```

Run `linchkdsk --help` or `man linchkdsk` for the full reference. The
repository also contains `USER_GUIDE.md`, the bilingual (FR/EN) user manual.

## Options

| Option | Effect |
|---|---|
| `/scan` | read-only check |
| `/offlinescan` | read-only offline check |
| `/spotfix` | targeted repair (read-only in this version) |
| `/f` | standard repair |
| `/r` | `/f` + bad-cluster scan/relocation |
| `/x` | force dismount |
| `/v` | verbose output |
| `/i` | skip index verification |
| `/c` | skip index cycle checks |
| `/b` | re-evaluate bad clusters (implies `/r`) |
| `/l:size` | log file size in KB |
| `--replay` | replay a dirty `$LogFile` (delegated to `ntfsrecover`) |
| `--undo N` | undo the last N transaction sets (delegated to `ntfsrecover -u`) |
| `--secure-rebuild` | rebuild security indexes from `$SDS` |
| `--raw-info` | BPB and runlists without mounting |

## Exit codes

| Code | Meaning |
|---|---|
| 0 | No errors found |
| 1 | Errors found and fixed |
| 2 | Errors found, not fixed (read-only or refused) |
| 4 | Internal error / volume could not be opened |

## Safety rules

1. Never run `/f` or `/r` on a writable mounted volume. Unmount it first or
   use `/x`.
2. On a real disk, always start with `/scan`.
3. For heavy repairs (`/r`), work on a copy of the volume (`dd`,
   `ntfsclone`).
4. `--replay`, `--undo` and `--secure-rebuild` write only after strict
   validation; otherwise they refuse and leave the volume untouched.
5. A volume flagged "scheduled for check" (unclean Windows shutdown) is best
   repaired by Windows itself.

## License

The linchkdsk source code is released under the MIT license (see `LICENSE`).

The binary links against **libntfs-3g (GPLv2)** and can invoke the separate
**`ntfsrecover`** program (GPLv2), so distributed binaries are effectively
covered by the GPLv2.

NTFS is a filesystem format; this project is not affiliated with Microsoft.
