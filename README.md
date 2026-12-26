# dupfinder

A fast, lightweight command-line duplicate file finder and cleaner written in pure C with zero external dependencies.

Instead of relying on file names, `dupfinder` uses a multi-tier pipeline (size sorting, hard-link filtering, 4 KB XXH64 partial hashing, 64 KB sequential comparison, and single-pass full hashing with exact byte verification) to identify identical files safely and clean up storage interactively.

---

## Features

- **Native Windows Wide API (`_WIN32`)**:
  - Uses `FindFirstFileExW` (`FindExInfoBasic` + `FIND_FIRST_EX_LARGE_FETCH`, with fallback for pre-Windows 7) to read file sizes straight from directory listings without extra `stat()` calls.
  - Uses `CreateFileW` (`FILE_FLAG_SEQUENTIAL_SCAN`) + `ReadFile` and `DeleteFileW` for fast sequential I/O and full Unicode / long-path (`\\?\`) support.
  - Skips NTFS junctions and reparse points (`FILE_ATTRIBUTE_REPARSE_POINT`) to avoid infinite recursion.
  - Detects NTFS hard links via `GetFileInformationByHandle` (`dwVolumeSerialNumber` + file index) so hard links are never mistaken for removable duplicates.
  - Parses Unicode CLI arguments via `GetCommandLineW` / `CommandLineToArgvW` with UTF-8 console output.
- **Portable POSIX Fallback**: Compiles and runs on Linux and macOS using `lstat()`, `S_ISDIR`/`S_ISREG`, and inode/device hard-link detection.
- **Dynamic Memory & Packed Path Arena**: No fixed file-count or path-length limits; stores compact `56`-byte entries referencing a packed UTF-8 string arena.
- **Multi-Tier Duplicate Detection**:
  1. **Size Sort**: Groups files by size and immediately skips unique sizes (`0` bytes read).
  2. **Hard-Link Deduplication**: Collapses links referencing the same underlying file before reading bytes.
  3. **4 KB Partial Hash**: Streaming XXH64 fingerprint over the first 4 KB rejects most non-duplicates instantly.
  4. **64 KB Compare / Full Hash**: Direct 64 KB comparison for pairs (or files ≤ 4 KB), and single-pass full XXH64 hashing + exact byte-by-byte verification for groups of 3+ larger files (zero false positives).
- **Interactive Grouped Cleanup**: Prompts once per identical group (choose which copy to keep or skip) and reports freed disk space.
- **Zero External Dependencies**: Builds into a tiny standalone executable.

---

## Project Structure

```text
dupfinder/
├── .github/
│   └── workflows/
│       └── build.yml   # CI build matrix (Linux GCC, Windows MSVC & MinGW-w64)
├── include/
│   ├── comparator.h    # XXH64 hashing & 64 KB comparison prototypes
│   └── scanner.h       # Dynamic FileList arena & platform I/O prototypes
├── src/
│   ├── comparator.c    # Streaming XXH64 hashing & sequential file comparison
│   ├── scanner.c       # Win32 Wide API / POSIX scanner & string arena
│   └── main.c          # CLI entry point, multi-tier pipeline & interactive prompts
├── .gitignore
├── Makefile
└── README.md
```

---

## Download (No Compiler Required)

Windows users do **not** need GCC, MinGW, or MSVC installed. Download a prebuilt, standalone executable from the [Releases page](https://github.com/zenkai7171-spec/dupfinder/releases):

- **`dupfinder-win-x64.exe`** — 64-bit Windows (recommended for modern PCs)
- **`dupfinder-win-x86.exe`** — 32-bit Windows (compatible with older 32-bit PCs and 64-bit Windows)
- **`SHA256SUMS.txt`** — SHA-256 checksums for verifying downloads

> **Note:** Because the binary is unsigned, Windows SmartScreen may show a warning on first run. Click **More info → Run anyway**, or verify the file hash against `SHA256SUMS.txt`.

---

## Build (From Source)

### Windows (MSVC)

Produces a standalone static executable with no DLL dependencies:

```bat
cl /O2 /MT /Iinclude src\main.c src\scanner.c src\comparator.c /Fe:dupfinder.exe
```

### Windows (MinGW-w64)

```sh
gcc -std=c11 -O2 -s -static -Iinclude src/*.c -lshell32 -o dupfinder.exe
```

### Linux / macOS (Make)

```sh
make
```

Or directly with `gcc`:

```sh
gcc -std=c11 -O2 -Wall -Wextra -Wpedantic -Iinclude src/*.c -o dupfinder
```

---

## Usage

```sh
dupfinder <folder-path>
```

Example:

```sh
dupfinder .
dupfinder "C:\Users\You\Downloads"
```

For each duplicate pair:
- `1` — Delete `[2]` (keep `[1]`)
- `2` — Delete `[1]` (keep `[2]`)
- `3` — Skip (keep both)

For groups of 3+ identical files:
- Enter the copy number (`1`–`N`) to **keep** (deletes the remaining copies), or `s` to skip.
