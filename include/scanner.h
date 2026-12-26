#ifndef SCANNER_H
#define SCANNER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    DF_ENTRY_HAS_ID      = 1u << 0,
    DF_ENTRY_HAS_PARTIAL = 1u << 1,
    DF_ENTRY_HAS_FULL    = 1u << 2,
    DF_ENTRY_DELETED     = 1u << 3
};

typedef struct {
    size_t path_offset;      // Byte offset into FileList.arena (safe across realloc)
    size_t dir_idx;          // Index into FileList.dirs for parent directory
    uint64_t size;           // File size in bytes
    uint64_t partial_hash;   // Hash of first PARTIAL_HASH_SIZE bytes
    uint64_t full_hash;      // Hash of full file content
    uint64_t dev;            // Volume / device identifier
    uint64_t ino;            // File index / inode identifier
    uint8_t flags;           // DF_ENTRY_* bitflags
} FileEntry;

typedef struct {
    size_t path_offset;      // Byte offset into FileList.arena
    size_t path_len;         // Length of folder path (excluding NUL)
    size_t parent_idx;       // Index of parent folder in FileList.dirs (SIZE_MAX for root)
    size_t depth;            // Nesting depth (0 for root folder)
    size_t total_files;      // Recursive count of regular files inside this folder
    size_t direct_subdirs;   // Count of direct child subfolders
    uint64_t total_size;     // Recursive byte size of all files inside this folder
    uint64_t tree_hash;      // Deterministic hash of all contents under this folder
    bool incomplete;         // True if a symlink/reparse point or unreadable item was skipped
    bool removed;            // True once folder (or an ancestor) was removed
} DirEntry;

typedef struct {
    FileEntry *files;
    size_t count;
    size_t capacity;

    DirEntry *dirs;
    size_t dir_count;
    size_t dir_cap;

    char *arena;
    size_t arena_len;
    size_t arena_cap;
} FileList;

// Initializes an empty FileList with no allocated buffers.
void file_list_init(FileList *list);

// Frees all heap memory owned by list and resets it to empty.
void file_list_free(FileList *list);

// Returns the NUL-terminated UTF-8 path for file entry index idx.
const char *file_list_path(const FileList *list, size_t idx);

// Returns the NUL-terminated UTF-8 path for directory entry index dir_idx.
const char *file_list_dir_path(const FileList *list, size_t dir_idx);

// Recursively scans dir_path (UTF-8) and populates list->files and list->dirs.
// Returns 1 if the root directory was opened successfully, 0 on failure.
int scan_directory(const char *dir_path, FileList *list);

// Retrieves the unique file identity (device/volume + inode/file index).
// Used lazily on Windows for hard-link detection on same-size candidates.
// Returns true on success.
bool get_file_identity(const char *path, uint64_t *dev, uint64_t *ino);

// Removes a file by UTF-8 path.
// On Windows, moves the file to the Recycle Bin so deletion can be undone.
// Returns 0 on success, -1 on failure.
int delete_file_path(const char *path);

// Removes an entire folder (and everything inside it) by UTF-8 path.
// On Windows, moves the whole folder to the Recycle Bin in a single call.
// Returns 0 on success, -1 on failure.
int delete_folder_path(const char *path);

#ifdef _WIN32
#include <wchar.h>
// Opens the native Windows "Select Folder" dialog and returns a heap-allocated
// UTF-8 folder path, or NULL if the user clicked Cancel (or on error).
// Caller must free() the returned string.
char *pick_folder_dialog(void);
// Converts a UTF-8 path to a heap-allocated UTF-16 path, prepending \\?\ when needed
// for long paths. Caller must free() the returned buffer.
wchar_t *utf8_to_win_long_path(const char *utf8_path);
// Converts a UTF-16 string to a heap-allocated UTF-8 string. Caller must free().
char *wide_to_utf8(const wchar_t *wide_str);
#endif

#endif // SCANNER_H
