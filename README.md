# FastDedup

[![CI](https://github.com/kerem-ksm/FastDedup/actions/workflows/ci.yml/badge.svg)](https://github.com/kerem-ksm/FastDedup/actions/workflows/ci.yml)
![C11](https://img.shields.io/badge/language-C11-00599C.svg)
[![License: MIT](https://img.shields.io/badge/license-MIT-green.svg)](LICENSE)

A fast, multithreaded command-line tool written in C11 that finds byte-identical duplicate files
while reading as little of the disk as possible. It can then safely reclaim the space by
deleting the duplicates or replacing them with hardlinks.

It has zero dependencies: the SHA-256 implementation is its own and is verified against NIST
test vectors. The same code runs on Windows (Win32 API) and on POSIX systems. Linux and Windows
are tested in CI; macOS support is written but not yet CI-verified (see
[Platform status](#platform-status)).

## Overview & Problem Statement

Duplicate finders are usually slow for a simple reason: they hash every file. On a disk with
hundreds of gigabytes, that means reading hundreds of gigabytes, even though most files have
no duplicate at all.

FastDedup treats disk I/O as the cost to minimise.

- **Cheap checks first.** Files are compared by metadata, then by 8 KiB samples. Only files
  that still match are read in full.
- **Correct on real file systems.** Hardlinks are not reported as duplicates. Symlink and
  junction loops are cut. Cloud placeholders (OneDrive and similar) are not downloaded.
  Windows paths longer than 260 characters work through `\\?\` paths.
- **Hard to misuse.** Every destructive action is re-verified just before it happens, and it
  is impossible to delete every copy of a file.

## Architecture & 3-Stage Pipeline

```mermaid
flowchart LR
    A["Stage 0 · Walk<br/>iterative, loop-safe,<br/>metadata only"] --> B["Stage 1 · Size<br/>group by size,<br/>collapse hardlinks"]
    B -->|"same size ≥ 2"| C["Stage 2 · 8 KiB Partial<br/>SHA-256 of first + last 4 KiB<br/>(≤ 8 KiB files: final)"]
    C -->|"same partial hash"| D["Stage 3 · Parallel SHA-256<br/>full content, -j N workers,<br/>largest files first"]
    D --> R["Report<br/>text · JSON · CSV"]
    R --> E["Safe Action Engine<br/>--delete / --hardlink<br/>TOCTOU re-checks"]
```

| Stage | What it does | I/O cost |
|---|---|---|
| 0 Walk | Iterative directory traversal. Symlinks are skipped by default; with `--follow-symlinks` loops are cut using a set of visited directory IDs. | Directory metadata only |
| 1 Size | A file with a unique size cannot have a duplicate. Within each size group, files that share an identity (hardlinks) are merged into one. | **None** |
| 2 Partial | SHA-256 of the first and last 4 KiB. Files of 8 KiB or less are read whole, so their result is final. | ≤ 8 KiB per candidate |
| 3 Full | Full SHA-256 with a 1 MiB buffer, spread over a fixed-size worker pool. | Only files that are still candidates |

The full design document is in Turkish:
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md). It covers the data structures, the platform
layer, file-system edge cases and the decision log.

## Engineering Highlights

- **Memory-lean core data structures.** File records live in an **arena allocator**. Paths
  are stored once in a **tree-compressed path pool**: each directory is a (parent, name)
  node, so millions of paths do not repeat their prefixes. Grouping uses a keyless
  open-addressing **Robin Hood hash table**.
- **Lock-free worker buffers and byte-identical output.** Each file gets its own result slot.
  Each worker owns its path buffer and 1 MiB read buffer, and the scan data is only read.
  When a stage ends, the main thread adds up statistics and errors in input order. The hot
  path has no locks and no atomics, and the result does not depend on the thread count.
  CI checks this: the text, JSON and CSV reports from `-j 1`, `-j 2`, `-j 4` and `-j 8` are
  compared byte for byte.
- **TOCTOU protection on both files.** Just before each delete or link, the tool re-checks
  type, size, mtime and file identity (device plus 128-bit file ID or inode) of the target
  **and of the copy being kept**. A changed target is skipped. If the kept copy has changed
  or disappeared, the whole group is skipped, because otherwise the last real copy could be
  removed.
- **"Never delete every copy" invariant.** It is checked in every build type, before
  anything is touched. A mutation test shows the suite catches its removal.
- **Atomic hardlink replacement.** A hardlink to the kept file is created under a temporary
  name in the target's directory. It is then renamed over the target with `rename()` or
  `MoveFileExW(MOVEFILE_REPLACE_EXISTING)`. If the process is interrupted, the target is
  either the old file or the new link, never missing. Copies on another volume
  (`EXDEV` / `ERROR_NOT_SAME_DEVICE`) are reported and skipped. After the link, the tool
  checks that both names share one file identity.
- **NTFS mtime quirk.** On NTFS, the mtime in a directory listing (`FindFirstFile`) can lag
  behind the real value. The tool reads mtime again through a file handle before relying on
  it, so the TOCTOU check does not report false "changed" results.
- **Portable platform layer.** Paths are carried as WTF-8, so even ill-formed UTF-16 names
  survive a round trip. Thread, mutex and condition-variable wrappers use `CreateThread`,
  `SRWLOCK` and `CONDITION_VARIABLE` on Windows, and pthreads elsewhere.
- **Verified continuously.** All builds use `-Wall -Wextra -Wpedantic -Wshadow -Wconversion
  -Werror`. There are 12 CTest suites. On every push and PR, CI runs them under ASan + UBSan
  (GCC and Clang) and ThreadSanitizer on Linux, plus a Release build on Windows (MinGW-w64).

## Benchmarks

The test tree is synthetic, about 1.1 GB, and generated by
[`bench/make_tree.py`](bench/make_tree.py). It contains:

- 3,640 files in total;
- 30 duplicate groups of 3 × 4 MiB;
- 150 same-size 4 MiB files with different content;
- 200 small duplicate pairs;
- 3,000 unique small files.

Measured on a Release build (MinGW-w64 GCC 16, `-O3`) on an Intel Core i5-12400F (6 cores,
12 threads) running Windows 10. The page cache was warm, so the numbers show CPU and hashing
throughput. Each figure is the median of 5 runs.

| Threads | Wall time | Speed-up |
|---|---:|---:|
| `-j 1` | 1.444 s | 1.0× |
| `-j 2` | 0.762 s | 1.9× |
| `-j 4` | 0.434 s | 3.3× |
| `-j 8` (default cap) | 0.297 s | **4.9×** |

All thread counts produced the same JSON report, byte for byte.

**How much was actually read**

| | Bytes |
|---|---:|
| Scanned (total size of all files) | 1,108,507,366 (1.03 GiB) |
| Read by the pipeline | 382,153,365 (364 MiB) — **34.5 %** |
| … of which true duplicates (must be hashed in full) | 377,487,360 (360 MiB) |
| … everything else | 4,666,005 (4.5 MiB) |

The 150 same-size decoys (600 MiB) cost only 8 KiB of reads each, and the 3,000 unique files
cost nothing. Reads track how much duplicate data exists, not how big the disk is.

Run it yourself:

```sh
python bench/make_tree.py /tmp/fd_bench
fastdedup -j 1 -f json -o j1.json /tmp/fd_bench
fastdedup -j 8 -f json -o j8.json /tmp/fd_bench
```

## Build & Usage

You need CMake ≥ 3.20 and a C11 compiler.

**Windows** (MinGW-w64 GCC; for example `winget install BrechtSanders.WinLibs.POSIX.UCRT`,
plus CMake and Ninja):

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

**Linux / macOS** (macOS: see [Platform status](#platform-status)):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

**Sanitizer builds** (Linux/macOS, GCC or Clang). ASan and TSan cannot be used in the same
binary, so each has its own option:

```sh
cmake -S . -B build-asan -DFASTDEDUP_SANITIZE_ADDRESS=ON   # ASan + UBSan
cmake -S . -B build-tsan -DFASTDEDUP_SANITIZE_THREAD=ON    # ThreadSanitizer
```

### Reporting (never modifies anything)

```sh
fastdedup ~/Photos                                  # human-readable report
fastdedup -f json -o report.json D:\Archive E:\Backup
fastdedup -f csv --min-size 1M ~/Downloads > dups.csv
fastdedup -j 2 /mnt/hdd                             # fewer threads suit spinning disks
```

### Reclaiming space

```sh
# Preview: run every check, change nothing
fastdedup --delete --keep shortest --yes --dry-run ~/Photos

# Interactive: choose the copy to keep in each group (Enter accepts the suggestion)
fastdedup --delete --keep oldest ~/Photos

# Batch: keep the newest copy, delete the rest without asking
fastdedup --delete --keep newest --yes ~/Photos

# Replace duplicates with hardlinks to the kept copy
fastdedup --hardlink --keep oldest --yes D:\Archive
```

- `--keep oldest|newest|shortest` picks the copy to keep. Ties are broken deterministically.
- `--yes` requires `--keep`. There is no silent default for which copy survives.
- Deletion is permanent: files do not go to the Recycle Bin or Trash.

**Exit codes:**

| Code | Meaning |
|---|---|
| `0` | No duplicates |
| `1` | Duplicates found |
| `2` | Some paths were unreadable, or an action was skipped or failed |
| `3` | Usage or fatal error |

### Platform status

| Platform | Compiler | CI on every push / PR |
|---|---|---|
| Linux (Ubuntu) | GCC, Clang | ✅ ASan + UBSan (both), TSan (Clang) |
| Windows | MinGW-w64 GCC | ✅ Release |
| macOS | Apple Clang | ⚠️ Not in the default matrix |

The POSIX code path is the same one that passes on Linux, and the Darwin specifics
(`st_mtimespec`, `_DARWIN_C_SOURCE`) are handled. However, GitHub never assigned a macOS runner
to this repository; the jobs were cancelled before they started. The macOS job therefore lives
in a separate, manually triggered workflow
([`.github/workflows/macos.yml`](.github/workflows/macos.yml)). It will return to the default
matrix once it passes there.

## Limitations & v2 Roadmap

- **Per-device I/O queues.** `-j` is global. A v2 would detect HDD vs SSD
  (`StorageDeviceSeekPenaltyProperty`, `/sys/block/*/queue/rotational`). It would run 1–2
  readers per spinning disk in on-disk order, and full parallelism on SSDs.
- **Recycle Bin / Trash** (`--trash`) via `IFileOperation`, the freedesktop Trash
  specification, and `NSFileManager`.
- **Cross-device hardlinks.** Hardlinks cannot span volumes, so such copies are skipped
  today. A v2 could pick one keeper per volume, or offer delete or reflink (`FICLONE`,
  `clonefile`) as a fallback.
- **More v2 work:**
  - SHA-NI / ARMv8 SHA-256 instructions;
  - a persistent hash cache keyed by (device, file ID, size, mtime);
  - a progress bar and graceful `Ctrl+C`;
  - a parallel directory walker;
  - `--exclude`, `--one-file-system` and `--paranoid` (byte-by-byte confirmation).
- **Benchmark caveat.** The numbers above use a warm page cache. On a cold HDD, I/O
  dominates and more threads can be slower.

## License

MIT, see [LICENSE](LICENSE).
