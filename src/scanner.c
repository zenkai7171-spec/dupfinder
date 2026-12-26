#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include "scanner.h"

#ifdef _WIN32
#define PATH_SEP '\\'
#define STAT_FUNC stat
#else
#define PATH_SEP '/'
#define STAT_FUNC lstat
#endif

static int scan_recursive(const char *dir_path, FileList *list, bool *warned_limit) {
    DIR *d = opendir(dir_path);
    if (!d) {
        return 0;
    }

    size_t dir_len = strlen(dir_path);
    bool has_trailing_sep = (dir_len > 0 &&
                             (dir_path[dir_len - 1] == '/' || dir_path[dir_len - 1] == '\\'));

    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        // Skip current (.) and parent (..) directory entries
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        char full_path[MAX_PATH_LEN];
        int written;
        if (has_trailing_sep) {
            written = snprintf(full_path, sizeof(full_path), "%s%s", dir_path, entry->d_name);
        } else {
            written = snprintf(full_path, sizeof(full_path), "%s%c%s", dir_path, PATH_SEP, entry->d_name);
        }

        if (written < 0 || (size_t)written >= sizeof(full_path)) {
            fprintf(stderr, "Warning: Skipping path exceeding %d bytes: %s%c%s\n",
                    MAX_PATH_LEN - 1, dir_path, PATH_SEP, entry->d_name);
            continue;
        }

        struct stat st;
        if (STAT_FUNC(full_path, &st) != 0) {
            continue;
        }

        if (S_ISDIR(st.st_mode)) {
            scan_recursive(full_path, list, warned_limit);
        } else if (S_ISREG(st.st_mode)) {
            if (list->count < MAX_FILES) {
                FileEntry *fe = &list->files[list->count];
                memcpy(fe->path, full_path, (size_t)written + 1);
                fe->size = (long long)st.st_size;
#ifndef _WIN32
                fe->has_file_id = true;
                fe->dev = (unsigned long long)st.st_dev;
                fe->ino = (unsigned long long)st.st_ino;
#else
                fe->has_file_id = false;
                fe->dev = 0;
                fe->ino = 0;
#endif
                list->count++;
            } else if (!*warned_limit) {
                fprintf(stderr, "Warning: Reached maximum file limit (%d); remaining files skipped.\n",
                        MAX_FILES);
                *warned_limit = true;
            }
        }
    }

    closedir(d);
    return 1;
}

int scan_directory(const char *dir_path, FileList *list) {
    if (!dir_path || !list) {
        return 0;
    }

    list->count = 0;
    bool warned_limit = false;
    return scan_recursive(dir_path, list, &warned_limit);
}
