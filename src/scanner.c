#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "scanner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#ifdef _MSC_VER
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#endif
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

void file_list_init(FileList *list) {
    if (!list) {
        return;
    }
    list->files = NULL;
    list->count = 0;
    list->capacity = 0;
    list->dirs = NULL;
    list->dir_count = 0;
    list->dir_cap = 0;
    list->arena = NULL;
    list->arena_len = 0;
    list->arena_cap = 0;
}

void file_list_free(FileList *list) {
    if (!list) {
        return;
    }
    free(list->files);
    free(list->dirs);
    free(list->arena);
    file_list_init(list);
}

const char *file_list_path(const FileList *list, size_t idx) {
    return list->arena + list->files[idx].path_offset;
}

const char *file_list_dir_path(const FileList *list, size_t dir_idx) {
    return list->arena + list->dirs[dir_idx].path_offset;
}

static bool file_list_reserve_entry(FileList *list) {
    if (list->count < list->capacity) {
        return true;
    }

    size_t new_cap = (list->capacity == 0) ? 64 : list->capacity * 2;
    if (new_cap < list->capacity || new_cap > SIZE_MAX / sizeof(FileEntry)) {
        return false;
    }

    FileEntry *grown = realloc(list->files, new_cap * sizeof(FileEntry));
    if (!grown) {
        return false;
    }

    list->files = grown;
    list->capacity = new_cap;
    return true;
}

static bool file_list_reserve_dir(FileList *list) {
    if (list->dir_count < list->dir_cap) {
        return true;
    }

    size_t new_cap = (list->dir_cap == 0) ? 32 : list->dir_cap * 2;
    if (new_cap < list->dir_cap || new_cap > SIZE_MAX / sizeof(DirEntry)) {
        return false;
    }

    DirEntry *grown = realloc(list->dirs, new_cap * sizeof(DirEntry));
    if (!grown) {
        return false;
    }

    list->dirs = grown;
    list->dir_cap = new_cap;
    return true;
}

static bool file_list_append_path(FileList *list, const char *path, size_t path_len, size_t *out_offset) {
    if (path_len == SIZE_MAX) {
        return false;
    }
    size_t needed = path_len + 1;
    if (needed > SIZE_MAX - list->arena_len) {
        return false;
    }
    size_t required = list->arena_len + needed;

    if (required > list->arena_cap) {
        size_t new_cap = (list->arena_cap == 0) ? 4096 : list->arena_cap;
        while (new_cap < required) {
            if (new_cap > SIZE_MAX / 2) {
                new_cap = required;
                break;
            }
            new_cap *= 2;
        }

        char *grown = realloc(list->arena, new_cap);
        if (!grown) {
            return false;
        }
        list->arena = grown;
        list->arena_cap = new_cap;
    }

    *out_offset = list->arena_len;
    memcpy(list->arena + list->arena_len, path, path_len);
    list->arena[list->arena_len + path_len] = '\0';
    list->arena_len += needed;
    return true;
}

static bool file_list_add_dir(FileList *list, const char *path, size_t path_len,
                              size_t parent_idx, size_t depth, size_t *out_dir_idx) {
    if (!file_list_reserve_dir(list)) {
        return false;
    }

    size_t offset = 0;
    if (!file_list_append_path(list, path, path_len, &offset)) {
        return false;
    }

    size_t idx = list->dir_count++;
    DirEntry *de = &list->dirs[idx];
    de->path_offset = offset;
    de->path_len = path_len;
    de->parent_idx = parent_idx;
    de->depth = depth;
    de->total_files = 0;
    de->direct_subdirs = 0;
    de->total_size = 0;
    de->tree_hash = 0;
    de->incomplete = false;
    de->removed = false;

    if (parent_idx != SIZE_MAX) {
        list->dirs[parent_idx].direct_subdirs++;
    }

    *out_dir_idx = idx;
    return true;
}

static bool file_list_add(FileList *list, const char *path, size_t path_len,
                          size_t dir_idx, uint64_t size,
                          bool has_id, uint64_t dev, uint64_t ino) {
    if (!file_list_reserve_entry(list)) {
        return false;
    }

    size_t offset = 0;
    if (!file_list_append_path(list, path, path_len, &offset)) {
        return false;
    }

    FileEntry *fe = &list->files[list->count];
    fe->path_offset = offset;
    fe->dir_idx = dir_idx;
    fe->size = size;
    fe->partial_hash = 0;
    fe->full_hash = 0;
    fe->dev = dev;
    fe->ino = ino;
    fe->flags = has_id ? DF_ENTRY_HAS_ID : 0u;
    list->count++;

    // Record direct file count and size on the parent directory (rolled up later).
    list->dirs[dir_idx].total_files++;
    list->dirs[dir_idx].total_size += size;
    return true;
}

#ifdef _WIN32

char *wide_to_utf8(const wchar_t *wide_str) {
    if (!wide_str) {
        return NULL;
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide_str, -1, NULL, 0, NULL, NULL);
    if (needed <= 0) {
        return NULL;
    }
    char *out = malloc((size_t)needed);
    if (!out) {
        return NULL;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, wide_str, -1, out, needed, NULL, NULL) <= 0) {
        free(out);
        return NULL;
    }
    return out;
}

static wchar_t *utf8_to_wide_raw(const char *utf8_str) {
    if (!utf8_str) {
        return NULL;
    }
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8_str, -1, NULL, 0);
    if (needed <= 0) {
        return NULL;
    }
    wchar_t *out = malloc((size_t)needed * sizeof(wchar_t));
    if (!out) {
        return NULL;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, utf8_str, -1, out, needed) <= 0) {
        free(out);
        return NULL;
    }
    return out;
}

static bool has_long_path_prefix(const wchar_t *w) {
    return w[0] == L'\\' && w[1] == L'\\' && w[2] == L'?' && w[3] == L'\\';
}

// Returns a heap-allocated wide path prefixed with \\?\ (or \\?\UNC\) when the
// path is long enough to exceed legacy MAX_PATH limits.
static wchar_t *ensure_win_long_path_w(const wchar_t *path) {
    if (!path) {
        return NULL;
    }
    size_t len = wcslen(path);

    if (has_long_path_prefix(path) || len < 248) {
        wchar_t *copy = malloc((len + 1) * sizeof(wchar_t));
        if (!copy) {
            return NULL;
        }
        memcpy(copy, path, (len + 1) * sizeof(wchar_t));
        return copy;
    }

    DWORD abs_len = GetFullPathNameW(path, 0, NULL, NULL);
    if (abs_len == 0) {
        return NULL;
    }

    wchar_t *abs_buf = malloc((size_t)abs_len * sizeof(wchar_t));
    if (!abs_buf) {
        return NULL;
    }

    DWORD written = GetFullPathNameW(path, abs_len, abs_buf, NULL);
    if (written == 0 || written >= abs_len) {
        free(abs_buf);
        return NULL;
    }

    // \\?\ disables automatic slash conversion, so normalize '/' to '\'.
    for (DWORD i = 0; i < written; i++) {
        if (abs_buf[i] == L'/') {
            abs_buf[i] = L'\\';
        }
    }

    if (has_long_path_prefix(abs_buf)) {
        return abs_buf;
    }

    bool is_unc = (written >= 2 && abs_buf[0] == L'\\' && abs_buf[1] == L'\\');
    const wchar_t *prefix = is_unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
    size_t prefix_len = wcslen(prefix);
    size_t skip = is_unc ? 2 : 0;
    size_t tail_len = (size_t)written - skip;

    wchar_t *result = malloc((prefix_len + tail_len + 1) * sizeof(wchar_t));
    if (!result) {
        free(abs_buf);
        return NULL;
    }

    memcpy(result, prefix, prefix_len * sizeof(wchar_t));
    memcpy(result + prefix_len, abs_buf + skip, tail_len * sizeof(wchar_t));
    result[prefix_len + tail_len] = L'\0';
    free(abs_buf);
    return result;
}

wchar_t *utf8_to_win_long_path(const char *utf8_path) {
    wchar_t *raw = utf8_to_wide_raw(utf8_path);
    if (!raw) {
        return NULL;
    }
    wchar_t *long_path = ensure_win_long_path_w(raw);
    free(raw);
    return long_path;
}

static HANDLE find_first_fast(const wchar_t *pattern, WIN32_FIND_DATAW *ffd) {
    HANDLE h = FindFirstFileExW(pattern,
                                FindExInfoBasic,
                                ffd,
                                FindExSearchNameMatch,
                                NULL,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_INVALID_PARAMETER) {
        // Fallback for Windows versions prior to Windows 7 / Server 2008 R2.
        h = FindFirstFileExW(pattern,
                             FindExInfoStandard,
                             ffd,
                             FindExSearchNameMatch,
                             NULL,
                             0);
    }
    return h;
}

static int scan_recursive_w(const wchar_t *dir_path, size_t dir_idx, FileList *list, bool *oom) {
    if (*oom) {
        return 0;
    }

    size_t dir_len = wcslen(dir_path);
    bool has_sep = (dir_len > 0 &&
                    (dir_path[dir_len - 1] == L'\\' || dir_path[dir_len - 1] == L'/'));

    // Build "<dir>\*" using the extended-length prefix when needed.
    wchar_t *raw_pattern = malloc((dir_len + 3) * sizeof(wchar_t));
    if (!raw_pattern) {
        *oom = true;
        return 0;
    }
    memcpy(raw_pattern, dir_path, dir_len * sizeof(wchar_t));
    size_t p = dir_len;
    if (!has_sep) {
        raw_pattern[p++] = L'\\';
    }
    raw_pattern[p++] = L'*';
    raw_pattern[p] = L'\0';

    wchar_t *pattern = ensure_win_long_path_w(raw_pattern);
    free(raw_pattern);
    if (!pattern) {
        *oom = true;
        return 0;
    }

    WIN32_FIND_DATAW ffd;
    HANDLE hFind = find_first_fast(pattern, &ffd);
    free(pattern);

    if (hFind == INVALID_HANDLE_VALUE) {
        list->dirs[dir_idx].incomplete = true;
        return 0;
    }

    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) {
            continue;
        }

        // Skip NTFS junctions, symlinks, and other reparse points to avoid loops.
        // Mark this folder incomplete so we never wrongly treat it as a full duplicate folder.
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            list->dirs[dir_idx].incomplete = true;
            continue;
        }

        size_t name_len = wcslen(ffd.cFileName);
        size_t sep_len = has_sep ? 0 : 1;
        size_t child_len = dir_len + sep_len + name_len;

        wchar_t *child = malloc((child_len + 1) * sizeof(wchar_t));
        if (!child) {
            *oom = true;
            break;
        }
        memcpy(child, dir_path, dir_len * sizeof(wchar_t));
        if (!has_sep) {
            child[dir_len] = L'\\';
        }
        memcpy(child + dir_len + sep_len, ffd.cFileName, (name_len + 1) * sizeof(wchar_t));

        char *utf8_child = wide_to_utf8(child);
        if (!utf8_child) {
            free(child);
            *oom = true;
            break;
        }

        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            size_t child_dir_idx = 0;
            size_t parent_depth = list->dirs[dir_idx].depth;
            if (!file_list_add_dir(list, utf8_child, strlen(utf8_child),
                                   dir_idx, parent_depth + 1, &child_dir_idx)) {
                free(utf8_child);
                free(child);
                *oom = true;
                break;
            }
            free(utf8_child);
            scan_recursive_w(child, child_dir_idx, list, oom);
        } else {
            uint64_t size = ((uint64_t)ffd.nFileSizeHigh << 32) | (uint64_t)ffd.nFileSizeLow;
            if (!file_list_add(list, utf8_child, strlen(utf8_child), dir_idx, size, false, 0, 0)) {
                free(utf8_child);
                free(child);
                *oom = true;
                break;
            }
            free(utf8_child);
        }

        free(child);
    } while (FindNextFileW(hFind, &ffd) != 0);

    FindClose(hFind);
    return 1;
}

int scan_directory(const char *dir_path, FileList *list) {
    if (!dir_path || !list) {
        return 0;
    }

    wchar_t *wide_dir = utf8_to_wide_raw(dir_path);
    if (!wide_dir) {
        return 0;
    }

    size_t root_idx = 0;
    if (!file_list_add_dir(list, dir_path, strlen(dir_path), SIZE_MAX, 0, &root_idx)) {
        free(wide_dir);
        fprintf(stderr, "Error: Out of memory while scanning directory.\n");
        return 0;
    }

    bool oom = false;
    int ok = scan_recursive_w(wide_dir, root_idx, list, &oom);
    free(wide_dir);

    if (oom) {
        fprintf(stderr, "Error: Out of memory while scanning directory.\n");
        return 0;
    }
    return ok;
}

bool get_file_identity(const char *path, uint64_t *dev, uint64_t *ino) {
    if (!path || !dev || !ino) {
        return false;
    }

    wchar_t *wpath = utf8_to_win_long_path(path);
    if (!wpath) {
        return false;
    }

    HANDLE h = CreateFileW(wpath,
                           0,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL,
                           OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS,
                           NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    BY_HANDLE_FILE_INFORMATION info;
    bool ok = (GetFileInformationByHandle(h, &info) != 0);
    CloseHandle(h);
    if (!ok) {
        return false;
    }

    *dev = (uint64_t)info.dwVolumeSerialNumber;
    *ino = ((uint64_t)info.nFileIndexHigh << 32) | (uint64_t)info.nFileIndexLow;
    return true;
}

// Moves a file OR an entire folder to the Windows Recycle Bin so users can restore it.
int delete_file_path(const char *path) {
    if (!path) {
        return -1;
    }

    wchar_t *raw = utf8_to_wide_raw(path);
    if (!raw) {
        return -1;
    }

    // SHFileOperationW with FOF_ALLOWUNDO needs a full absolute path (otherwise
    // relative paths may be deleted permanently instead of going to Recycle Bin).
    DWORD abs_len = GetFullPathNameW(raw, 0, NULL, NULL);
    if (abs_len == 0) {
        free(raw);
        return -1;
    }

    // Allocate +1 extra wchar_t because pFrom must end with TWO NUL characters.
    wchar_t *from = malloc(((size_t)abs_len + 1) * sizeof(wchar_t));
    if (!from) {
        free(raw);
        return -1;
    }

    DWORD written = GetFullPathNameW(raw, abs_len, from, NULL);
    free(raw);
    if (written == 0 || written >= abs_len) {
        free(from);
        return -1;
    }

    // SHFileOperationW expects backslashes instead of forward slashes.
    for (DWORD i = 0; i < written; i++) {
        if (from[i] == L'/') {
            from[i] = L'\\';
        }
    }
    from[written] = L'\0';
    from[written + 1] = L'\0';

    SHFILEOPSTRUCTW op;
    memset(&op, 0, sizeof(op));
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;

    int rc = SHFileOperationW(&op);
    free(from);
    return (rc == 0 && !op.fAnyOperationsAborted) ? 0 : -1;
}

int delete_folder_path(const char *path) {
    // SHFileOperationW natively moves an entire folder and all its contents to Recycle Bin.
    return delete_file_path(path);
}

// Opens the built-in Windows "Select Folder" popup window.
char *pick_folder_dialog(void) {
    // Windows shell dialogs need COM initialized on the current thread.
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool com_initialized = SUCCEEDED(hr);

    BROWSEINFOW bi;
    memset(&bi, 0, sizeof(bi));
    bi.lpszTitle = L"Select a folder to scan for duplicate files:";
    // Return real filesystem folders only, using the modern resizable dialog.
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_NONEWFOLDERBUTTON;

    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (!pidl) {
        if (com_initialized) {
            CoUninitialize();
        }
        return NULL; // User pressed Cancel or closed the popup.
    }

    wchar_t selected[MAX_PATH];
    char *utf8_path = NULL;
    if (SHGetPathFromIDListW(pidl, selected)) {
        utf8_path = wide_to_utf8(selected);
    }

    CoTaskMemFree(pidl);
    if (com_initialized) {
        CoUninitialize();
    }
    return utf8_path;
}

#else // POSIX fallback

static int scan_recursive_posix(const char *dir_path, size_t dir_idx, FileList *list, bool *oom) {
    if (*oom) {
        return 0;
    }

    DIR *d = opendir(dir_path);
    if (!d) {
        list->dirs[dir_idx].incomplete = true;
        return 0;
    }

    size_t dir_len = strlen(dir_path);
    bool has_sep = (dir_len > 0 && dir_path[dir_len - 1] == '/');

    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        size_t name_len = strlen(entry->d_name);
        size_t sep_len = has_sep ? 0 : 1;
        size_t full_len = dir_len + sep_len + name_len;

        char *full_path = malloc(full_len + 1);
        if (!full_path) {
            *oom = true;
            break;
        }
        memcpy(full_path, dir_path, dir_len);
        if (!has_sep) {
            full_path[dir_len] = '/';
        }
        memcpy(full_path + dir_len + sep_len, entry->d_name, name_len + 1);

        struct stat st;
        if (lstat(full_path, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                size_t child_dir_idx = 0;
                size_t parent_depth = list->dirs[dir_idx].depth;
                if (!file_list_add_dir(list, full_path, full_len,
                                       dir_idx, parent_depth + 1, &child_dir_idx)) {
                    free(full_path);
                    *oom = true;
                    break;
                }
                scan_recursive_posix(full_path, child_dir_idx, list, oom);
            } else if (S_ISREG(st.st_mode) && st.st_size >= 0) {
                if (!file_list_add(list, full_path, full_len, dir_idx,
                                   (uint64_t)st.st_size,
                                   true,
                                   (uint64_t)st.st_dev,
                                   (uint64_t)st.st_ino)) {
                    free(full_path);
                    *oom = true;
                    break;
                }
            } else {
                // Symlink or special file skipped: mark folder incomplete for safety.
                list->dirs[dir_idx].incomplete = true;
            }
        } else {
            list->dirs[dir_idx].incomplete = true;
        }

        free(full_path);
        if (*oom) {
            break;
        }
    }

    closedir(d);
    return 1;
}

int scan_directory(const char *dir_path, FileList *list) {
    if (!dir_path || !list) {
        return 0;
    }

    size_t root_idx = 0;
    if (!file_list_add_dir(list, dir_path, strlen(dir_path), SIZE_MAX, 0, &root_idx)) {
        fprintf(stderr, "Error: Out of memory while scanning directory.\n");
        return 0;
    }

    bool oom = false;
    int ok = scan_recursive_posix(dir_path, root_idx, list, &oom);
    if (oom) {
        fprintf(stderr, "Error: Out of memory while scanning directory.\n");
        return 0;
    }
    return ok;
}

bool get_file_identity(const char *path, uint64_t *dev, uint64_t *ino) {
    if (!path || !dev || !ino) {
        return false;
    }
    struct stat st;
    if (lstat(path, &st) != 0) {
        return false;
    }
    *dev = (uint64_t)st.st_dev;
    *ino = (uint64_t)st.st_ino;
    return true;
}

int delete_file_path(const char *path) {
    if (!path) {
        return -1;
    }
    return (remove(path) == 0) ? 0 : -1;
}

int delete_folder_path(const char *path) {
    if (!path) {
        return -1;
    }

    DIR *d = opendir(path);
    if (!d) {
        return -1;
    }

    size_t dir_len = strlen(path);
    bool has_sep = (dir_len > 0 && path[dir_len - 1] == '/');
    int rc = 0;

    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        size_t name_len = strlen(entry->d_name);
        size_t sep_len = has_sep ? 0 : 1;
        size_t full_len = dir_len + sep_len + name_len;

        char *full_path = malloc(full_len + 1);
        if (!full_path) {
            rc = -1;
            break;
        }
        memcpy(full_path, path, dir_len);
        if (!has_sep) {
            full_path[dir_len] = '/';
        }
        memcpy(full_path + dir_len + sep_len, entry->d_name, name_len + 1);

        struct stat st;
        if (lstat(full_path, &st) != 0) {
            rc = -1;
        } else if (S_ISDIR(st.st_mode)) {
            if (delete_folder_path(full_path) != 0) {
                rc = -1;
            }
        } else {
            if (remove(full_path) != 0) {
                rc = -1;
            }
        }

        free(full_path);
        if (rc != 0) {
            break;
        }
    }

    closedir(d);
    if (rc != 0) {
        return -1;
    }
    return (rmdir(path) == 0) ? 0 : -1;
}

#endif // _WIN32
