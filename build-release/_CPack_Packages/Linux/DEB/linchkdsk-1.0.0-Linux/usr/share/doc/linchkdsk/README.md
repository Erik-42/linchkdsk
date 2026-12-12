# linchkdsk

**A Linux reimplementation of the Windows `chkdsk` repair pipeline for NTFS.**

`linchkdsk` is built from reverse engineering of the genuine Windows
components (`untfs.dll`, `ifsutil.dll`, `ulib.dll`) extracted from a Windows
PE image, combined with `libntfs-3g` and the reference `ntfsrecover` engine.
It is not a wrapper around `ntfsfix`: it reimplements the stage order, the
checks and the repair decisions of Windows `chkdsk`.

```
Stage 0  Initialise NTFS structures ($MFT, $LogFile, $Bitmap, $BadClus, ...)
Stage 1  Verify files (MFT records, $MFTMirr recovery)
Stage 2  Verify directory indexes ($I30), remove dangling/stale entries
Stage 3  Verify security descriptors ($Secure) and $Extend metadata
Stage 6  Journal replay ($LogFile)  -> delegated to ntfsrecover on real logs
Stage 4  Verify file data (bad-cluster scan)
Stage 5  Verify free space
Stage 7  Recover orphaned files into \found.NNN
```

## Status

| Area | State |
|---|---|
| CLI compatible with `chkdsk.exe` (`/f`, `/r`, `/x`, `/scan`, `/offlinescan`, `/spotfix`, `/c`, `/i`, `/b`, `/l`) | ✅ |
| MFT validation, raw record checks, `$MFTMirr` restore (FRS 0-3), record neutralisation | ✅ |
| Directory index: dangling/stale entry removal, lost-entry reconciliation from MFT | ✅ |
| Orphan recovery to `\found.NNN` | ✅ |
| `$Bitmap`: rebuilt from every attribute runlist, safe reconciliation | ✅ |
| `$BadClus:$Bad` runlist update + bad-cluster relocation | ✅ |
| `$Secure`: `$SDS` parsing, per-file `$SII` lookup, guarded `$SII`/`$SDH` rebuild, safe security_id reassignment | ✅ (end-to-end rebuild validation pending) |
| `$Extend`: `$ObjId`/`$Quota`/`$Reparse` children and `$O`/`$Q`/`$R` index traversal | verification ✅, rebuild ❌ |
| `$LogFile` replay | real journals delegated to the reference `ntfsrecover` (validated on a real crash); built-in engine for synthetic logs |
| Manual undo (`--undo N`) | operational (delegated to `ntfsrecover -u`) |
| Automatic undo of uncommitted transactions | ❌ (needs transaction table) |
| Full `$INDEX_ALLOCATION` B-tree rebuild | ❌ (targeted reconciliation only) |
| Attribute lists / extension records | read-side extents merge ✅, write-side ❌ |
| Edge cases: 4K sectors, variable index block size, `$LogFile` v2.0 guard | ✅ |
| Cross-validation on multiple Windows crash images | one real crash image validated; corpus needed |

**Safety first.** Anything that cannot be proven correct is refused instead of
written. `/scan` never writes. Repairs only run for `/f` and `/r`, and never on
a mounted read-write volume unless `/x` is given.

## Build

Dependencies: `cmake`, a C11 compiler, `libntfs-3g` headers (and optionally
the Linux headers for `ntfs3.h`).

```bash
# Debian/Ubuntu
sudo apt-get install -y libntfs-3g-dev build-essential cmake

cmake -S . -B build
cmake --build build -j"$(nproc)"
```

Root-free build (fetches the `ntfs-3g-dev` headers locally):

```bash
./scripts/setup-local-deps.sh
PKG_CONFIG_PATH=$HOME/.local/linchkdsk-deps/lib/pkgconfig cmake -S . -B build
cmake --build build -j"$(nproc)"
```

Without `libntfs-3g`, the build falls back to a stub mode: unit tests run, but
no volume can be opened.

## Installation and distribution packages

Build native packages for your distribution:

```bash
./scripts/build-package.sh          # builds Release + .deb and .tar.gz
# RPM:  GENERATORS=RPM ./scripts/build-package.sh   (requires rpmbuild)
```

Install the resulting package with the distro tool:

```bash
sudo apt install ./build-release/linchkdsk_1.0.0_amd64.deb   # Debian/Ubuntu
sudo dnf install ./build-release/linchkdsk-1.0.0-*.rpm       # Fedora
sudo pacman -U linchkdsk-1.0.0-1-x86_64.pkg.tar.zst          # Arch (PKGBUILD)
```

After installation the command is in the system `PATH`:

```bash
linchkdsk --help
man linchkdsk        # installed man page
```

The package installs:

| Path | Content |
|---|---|
| `/usr/bin/linchkdsk` | executable |
| `/usr/share/man/man8/linchkdsk.8` | man page |
| `/usr/share/bash-completion/completions/linchkdsk` | bash completion |
| `/usr/share/doc/linchkdsk/` | README, license |

Packaging metadata is provided for **Debian/Ubuntu** (CPack DEB),
**Fedora/openSUSE** (`packaging/linchkdsk.spec`) and **Arch**
(`packaging/PKGBUILD`).

Manual install to a custom prefix:

```bash
cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build -j"$(nproc)"
sudo cmake --install build
```

## Usage

```bash
# Read-only check
sudo ./build/linchkdsk /dev/sdX1 /scan /v

# Standard repair
sudo ./build/linchkdsk /dev/sdX1 /f

# Repair + bad-sector scan/relocation
sudo ./build/linchkdsk /dev/sdX1 /r

# Force dismount first
sudo ./build/linchkdsk /dev/sdX1 /f /x

# Real journal replay (delegated to ntfsrecover), then repair
sudo ./build/linchkdsk /dev/sdX1 /f --replay

# Undo the last transaction set (delegated to ntfsrecover -u)
sudo ./build/linchkdsk /dev/sdX1 /f --undo 1

# Rebuild security indexes from $SDS
sudo ./build/linchkdsk /dev/sdX1 /f --secure-rebuild

# Inspect a volume without mounting it
sudo ./build/linchkdsk --raw-info /dev/sdX1
```

### Options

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
| `--replay` | replay a dirty `$LogFile` |
| `--undo N` | undo the last N transaction sets |
| `--secure-rebuild` | rebuild `$SII`/`$SDH` from `$SDS` |
| `--raw-info` | BPB and runlists without mounting |

### Exit codes

| Code | Meaning |
|---|---|
| 0 | No errors found |
| 1 | Errors found and fixed |
| 2 | Errors found, not fixed (read-only or refused) |
| 4 | Internal error / volume could not be opened |

## Diagnostics and test helpers

```bash
linchkdsk --orphan-test image.img /file   # turn a file into an orphan
linchkdsk --reindex image.img 5           # re-index a directory from the MFT
linchkdsk --relocate image.img 12345      # relocate one cluster
```

## Tests

```bash
cd build && ctest --output-on-failure    # 5 unit tests
./scripts/smoke-test.sh                  # 42 end-to-end checks on throwaway images
ITERS=10 ./scripts/fuzz-test.sh          # random corruption, no-crash guarantees
./scripts/dm-bad-sector-test.sh          # simulated bad sector (loop + device-mapper)
```

The smoke suite covers: read-only behaviour, `/f` data preservation, `/r`
safety, MFT corruption detection/repair, dirty journal detection, synthetic
redo/undo, bitmap and HotFix replay, orphan recovery, dangling-index removal,
bad-cluster relocation and directory re-indexing.

The fuzz harness (`scripts/fuzz-test.sh`, 8 iterations by default) corrupts
random bytes in the MFT/index area and checks that neither `/scan` nor `/f`
crashes or hangs.

The bad-sector harness needs narrowly scoped passwordless sudo:

```bash
sudo ./scripts/install-sudoers.sh
```

## Architecture

```
linchkdsk (CLI)
  ├── libntfs-3g        mount, inode/attribute read/write, index APIs
  ├── raw driver        BPB, $MFT/$LogFile/$Bitmap/$BadClus runlists,
  │                     mapping-pairs encode/decode, USA-aware record RMW
  ├── repair engine     stages ported from untfs.dll behaviour
  └── ntfsrecover       reference engine for real $LogFile replay/undo
```

Key design points:

- Raw `$MFT:$DATA` reads are used for record validation, because
  `ntfs_inode_open()` silently refuses structurally broken records.
- Attribute handles keep their inode open to satisfy libntfs-3g lifetime
  rules.
- Index entries follow NTFS semantics: bit 0 = NODE (sub-node VCN),
  bit 1 = END; an END+NODE entry roots a non-resident index.
- `INDEX_ROOT` has a 16-byte `INDEX_HEADER` after the 16-byte root header;
  entry offsets are relative to that header.
- On-disk sector size (512 or 4096) is honoured by every USA fixup.

## Repository layout

```
linchkdsk/
├── src/            implementation (volume, stages, logfile, raw, index, ...)
├── include/        public headers and ntfs-3g stub
├── tests/          unit tests
├── scripts/        build helpers, smoke, fuzz, dm-error, packaging
├── completions/    bash completion
├── packaging/      RPM spec and Arch PKGBUILD
├── man/            linchkdsk.8
├── LICENSE
├── README.md       this file
├── USER_GUIDE.md   bilingual user manual (FR/EN)
└── STATUS.md       detailed implementation status
```

The reverse-engineering notes live one directory up:
`REVERSE_ENGINEERING_ANALYSIS.md`, `FSCTL_TO_LINUX_MAPPING.md`,
`IMPLEMENTATION_PLAN.md`.

## Safety rules

1. Never run `/f` or `/r` on a writable mounted volume. Use `/x` or unmount.
2. On a real disk, start with `/scan`.
3. Perform heavy repairs on a copy (`dd`, `ntfsclone`).
4. `--replay`, `--undo` and `--secure-rebuild` write only after strict
   validation; otherwise they refuse and leave the volume untouched.
5. A volume flagged “scheduled for check” (unclean Windows shutdown) is best
   repaired by Windows itself.

## Roadmap

- Port the per-opcode application engine from `playlog.c` (protected records
  via `cluster_index`, USA, `$MFTMirr` duplication) to make the built-in
  replay independent of `ntfsrecover`.
- Full `$INDEX_ALLOCATION` B-tree rebuild.
- `$Extend` rebuild (`$ObjId`, `$Quota`, `$Reparse`).
- Automatic undo of uncommitted transactions (transaction table decoding).
- Attribute-list write support (adding/removing extents), compressed and
  encrypted attributes, `$LogFile` v2.0 (currently detected and refused).
- Cross-validation against Windows `chkdsk` on a corpus of crash images.

## Credits

- NTFS on-disk documentation from the Linux-NTFS project and `libntfs-3g`.
- `ntfsrecover`/`playlog` (Tuxera ntfs-3g) used as the reference journal
  engine.
- Windows `untfs.dll` / `ifsutil.dll` reverse engineering documented in the
  companion analysis files.

## License and third-party components

The project source is released under the MIT license (see `LICENSE`).

The binary links against **`libntfs-3g` (GPLv2)** and can invoke the separate
**`ntfsrecover`** program (GPLv2). As a result, **distributed binaries are
effectively covered by the GPLv2**; the MIT terms apply to the original
linchkdsk code. Distro packages should reflect this in their license field
(`MIT AND GPL-2.0-or-later`).

NTFS is a filesystem format; this project is not affiliated with Microsoft.
