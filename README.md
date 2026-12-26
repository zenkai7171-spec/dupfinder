# dupfinder

A fast, lightweight duplicate file finder for Windows written in pure C — **tiny standalone `.exe`, zero dependencies, no commands required.**

Just double-click it, pick a folder, and clean up duplicate files safely (removed files go straight to your **Recycle Bin** on Windows).

---

## Download & Use (No Compiler, No Commands!)

1. Go to the [Releases page](https://github.com/zenkai7171-spec/dupfinder/releases).
2. Download **`dupfinder-win-x64.exe`** (or **`dupfinder-win-x86.exe`** for older 32-bit Windows PCs).
3. **Double-click** the file — a normal Windows **Select Folder** window pops up.
   - *(Tip: You can also **drag and drop** any folder directly onto the `.exe`!)*
4. Pick a folder to scan. `dupfinder` ignores empty (0-byte) files and shows each duplicate group with readable sizes (`B`, `KB`, `MB`, `GB`):
   - **Pair (2 files):** press `1` to keep `[1]`, `2` to keep `[2]`, or `3` to skip.
   - **Group (3+ files):** type the copy number to **keep** (moves the rest to Recycle Bin), or `s` to skip.
5. On Windows, removed copies are moved to the **Recycle Bin**, so you can always restore them if you change your mind.

> **SmartScreen note:** Because the `.exe` is unsigned, Windows may show *"Windows protected your PC"* on first run. Click **More info → Run anyway**, or verify the file against `SHA256SUMS.txt` on the Releases page.

---

## Why It's Safe & Fast

- **Whole-folder duplicate cleanup**: If an entire folder is an exact copy of another folder, `dupfinder` offers to move the **whole folder** to the Recycle Bin in a single keypress instead of asking file by file (and never removes a folder with extra unique files).
- **Moves to Recycle Bin on Windows**: Uses `SHFileOperationW` (`FOF_ALLOWUNDO`) instead of permanent deletion.
- **No false duplicates**: Compares actual file bytes before reporting any duplicate.
- **Skips empty (0-byte) files**: Avoids deleting placeholder files that free `0` bytes.
- **Skips hard links & junctions**: Never mistakes NTFS hard links for extra copies or loops inside folder junctions.
- **Fast multi-tier pipeline**:
  1. **Size sort** — skips files with unique sizes (`0` bytes read).
  2. **Hard-link check** — collapses links pointing to the same file data.
  3. **4 KB partial hash (XXH64)** — quickly rejects non-duplicates that only share a size.
  4. **64 KB sequential compare / full hash** — fast direct compare for pairs and single-pass hashing + byte-by-byte verification for groups of 3+.
- **Lightweight**: Dynamic memory arena with no fixed file-count or path-length limits.
- **Full Unicode & long-path support** on Windows.

---

## Command-Line Usage (Optional)

Power users can also pass a folder path directly:

```bat
dupfinder-win-x64.exe C:\Users\You\Downloads
dupfinder-win-x64.exe "D:\My Photos"
dupfinder-win-x64.exe D:\
```

*(Note: avoid putting a trailing backslash inside quotes like `"D:\"` in Windows CMD — write `D:\` without quotes instead.)*

---

## Build (From Source)

### Windows (MSVC)

```bat
cl /O2 /MT /Iinclude src\main.c src\scanner.c src\comparator.c /Fe:dupfinder.exe
```

### Windows (MinGW-w64)

```sh
gcc -std=c11 -O2 -s -static -Iinclude src/*.c -lshell32 -lole32 -o dupfinder.exe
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

## Project Structure

```text
dupfinder/
├── .github/
│   └── workflows/
│       └── build.yml   # CI matrix (Linux GCC, Windows MSVC x64/x86 & MinGW-w64) + releases
├── include/
│   ├── comparator.h    # XXH64 hashing & 64 KB comparison prototypes
│   └── scanner.h       # Dynamic FileList arena, folder picker & Recycle Bin prototypes
├── src/
│   ├── comparator.c    # Streaming XXH64 hashing & sequential file comparison
│   ├── scanner.c       # Win32 Wide API / POSIX scanner, folder picker & Recycle Bin
│   └── main.c          # Easy double-click / drag-and-drop UX & multi-tier pipeline
├── .gitignore
├── Makefile
└── README.md
```
