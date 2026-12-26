#ifndef SCANNER_H
#define SCANNER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    DF_ENTRY_HAS_ID      = 1u << 0,
    DF_ENTRY_HAS_PARTIAL = 1u << 1,
    DF_ENTRY_HAS_FULL    = 1u << 2
};

typedef struct {
    size_t path_offset;      // Byte offset into FileList.arena (safe across realloc)
    uint64_t size;           // File size in bytes
    uint64_t partial_hash;   // Hash of first PARTIAL_HASH_SIZE bytes
    uint64_t full_hash;      // Hash of full file content
    uint64_t dev;            // Volume / device identifier
    uint64_t ino;            // File index / inode identifier
    uint8_t flags;           // DF_ENTRY_* bitflags
} FileEntry;

typedef struct {
    FileEntry *files;
    size_t count;
    size_t capacity;

    char *arena;
    size_t arena_len;
    size_t arena_cap;
} FileList;

// Initializes an empty FileList with no allocated buffers.
void file_list_init(FileList *list);

// Frees all heap memory owned by list and resets it to empty.
void file_list_free(FileList *list);

// Returns the NUL-terminated UTF-8 path for entry index idx.
const char *file_list_path(const FileList *list, size_t idx);

// Recursively scans dir_path (UTF-8) and appends regular files to list.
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
