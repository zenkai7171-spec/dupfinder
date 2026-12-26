#include "comparator.h"
#include "scanner.h"

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#ifdef _MSC_VER
#pragma comment(lib, "shell32.lib")
#endif
#endif

// Used by portable C11 qsort comparators (single-threaded).
static const FileList *g_sort_list = NULL;

static int cmp_entries_by_size(const void *a, const void *b) {
    const FileEntry *ea = (const FileEntry *)a;
    const FileEntry *eb = (const FileEntry *)b;
    if (ea->size < eb->size) return -1;
    if (ea->size > eb->size) return 1;
    return strcmp(g_sort_list->arena + ea->path_offset,
                  g_sort_list->arena + eb->path_offset);
}

static int cmp_idx_by_id(const void *a, const void *b) {
    size_t ia = *(const size_t *)a;
    size_t ib = *(const size_t *)b;
    const FileEntry *ea = &g_sort_list->files[ia];
    const FileEntry *eb = &g_sort_list->files[ib];
    if (ea->dev < eb->dev) return -1;
    if (ea->dev > eb->dev) return 1;
    if (ea->ino < eb->ino) return -1;
    if (ea->ino > eb->ino) return 1;
    return strcmp(file_list_path(g_sort_list, ia), file_list_path(g_sort_list, ib));
}

static int cmp_idx_by_partial(const void *a, const void *b) {
    size_t ia = *(const size_t *)a;
    size_t ib = *(const size_t *)b;
    const FileEntry *ea = &g_sort_list->files[ia];
    const FileEntry *eb = &g_sort_list->files[ib];
    if (ea->partial_hash < eb->partial_hash) return -1;
    if (ea->partial_hash > eb->partial_hash) return 1;
    return strcmp(file_list_path(g_sort_list, ia), file_list_path(g_sort_list, ib));
}

static int cmp_idx_by_full(const void *a, const void *b) {
    size_t ia = *(const size_t *)a;
    size_t ib = *(const size_t *)b;
    const FileEntry *ea = &g_sort_list->files[ia];
    const FileEntry *eb = &g_sort_list->files[ib];
    if (ea->full_hash < eb->full_hash) return -1;
    if (ea->full_hash > eb->full_hash) return 1;
    return strcmp(file_list_path(g_sort_list, ia), file_list_path(g_sort_list, ib));
}

// Reads a line from stdin safely.
// Returns:  1 if a line was parsed as integer in [1, max_val] (stored in *out_val)
//           2 if user explicitly chose skip ('s'/'S', when allow_skip is true)
//           0 for invalid input
//          -1 on EOF
static int read_menu_choice(size_t max_val, bool allow_skip, size_t *out_val) {
    char buf[64];
    if (!fgets(buf, sizeof(buf), stdin)) {
        return -1;
    }

    if (strchr(buf, '\n') == NULL) {
        int c;
        while ((c = getchar()) != '\n' && c != EOF) {
        }
        return 0;
    }

    char *p = buf;
    while (*p == ' ' || *p == '\t') {
        p++;
    }

    if (allow_skip && (*p == 's' || *p == 'S')) {
        p++;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
        }
        return (*p == '\0') ? 2 : 0;
    }

    char *end = NULL;
    errno = 0;
    long long val = strtoll(p, &end, 10);
    if (errno != 0 || end == p || val < 1 || (uint64_t)val > (uint64_t)max_val) {
        return 0;
    }

    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') {
        end++;
    }
    if (*end != '\0') {
        return 0;
    }

    *out_val = (size_t)val;
    return 1;
}

// Formats a byte count into a friendly string like "512 B", "12.50 KB", "4.20 MB", or "1.85 GB".
static void format_bytes(uint64_t bytes, char *buf, size_t buf_size) {
    const double KB = 1024.0;
    const double MB = KB * 1024.0;
    const double GB = MB * 1024.0;

    if (bytes < 1024U) {
        snprintf(buf, buf_size, "%llu B", (unsigned long long)bytes);
    } else if ((double)bytes < MB) {
        snprintf(buf, buf_size, "%.2f KB", (double)bytes / KB);
    } else if ((double)bytes < GB) {
        snprintf(buf, buf_size, "%.2f MB", (double)bytes / MB);
    } else {
        snprintf(buf, buf_size, "%.2f GB", (double)bytes / GB);
    }
}

#ifdef _WIN32
#define ACTION_VERB_CAP "Move"
#define ACTION_PAST     "Moved to Recycle Bin"
#define ACTION_FAIL     "Failed to move to Recycle Bin"
#define ACTION_NOTE     " (to Recycle Bin)"
#define ACTION_PLURAL   "moves the other"
#else
#define ACTION_VERB_CAP "Delete"
#define ACTION_PAST     "Deleted"
#define ACTION_FAIL     "Failed to delete"
#define ACTION_NOTE     ""
#define ACTION_PLURAL   "deletes the other"
#endif

static bool handle_duplicate_group(const FileList *list,
                                   const size_t *group,
                                   size_t group_len,
                                   size_t *dup_groups,
                                   size_t *dup_files,
                                   uint64_t *bytes_freed) {
    uint64_t size = list->files[group[0]].size;
    char size_str[32];
    format_bytes(size, size_str, sizeof(size_str));

    (*dup_groups)++;
    (*dup_files) += (group_len - 1);

    printf("----------------------------------------\n");
    if (group_len == 2) {
        const char *p1 = file_list_path(list, group[0]);
        const char *p2 = file_list_path(list, group[1]);
        printf("[DUPLICATE FOUND] (%s each)\n", size_str);
        printf("  [1] %s\n", p1);
        printf("  [2] %s\n", p2);
        printf("Actions:\n");
        printf("  1. %s [2]%s (Keep [1])\n", ACTION_VERB_CAP, ACTION_NOTE);
        printf("  2. %s [1]%s (Keep [2])\n", ACTION_VERB_CAP, ACTION_NOTE);
        printf("  3. Skip (Keep both)\n");
        printf("Enter choice (1-3): ");

        size_t choice = 0;
        int rc = read_menu_choice(3, false, &choice);
        if (rc == -1) {
            printf("\n-> Input ended (EOF). Stopping interactive prompts.\n\n");
            return false;
        }
        if (rc == 0) {
            printf("-> Invalid choice, skipped.\n\n");
            return true;
        }

        if (choice == 1) {
            if (delete_file_path(p2) == 0) {
                printf("-> %s: %s\n", ACTION_PAST, p2);
                *bytes_freed += size;
            } else {
                printf("-> Error: %s %s\n", ACTION_FAIL, p2);
            }
        } else if (choice == 2) {
            if (delete_file_path(p1) == 0) {
                printf("-> %s: %s\n", ACTION_PAST, p1);
                *bytes_freed += size;
            } else {
                printf("-> Error: %s %s\n", ACTION_FAIL, p1);
            }
        } else {
            printf("-> Skipped.\n");
        }
        printf("\n");
        return true;
    }

    printf("[DUPLICATE GROUP] (%zu identical files, %s each)\n",
           group_len, size_str);
    for (size_t k = 0; k < group_len; k++) {
        printf("  [%zu] %s\n", k + 1, file_list_path(list, group[k]));
    }
    printf("Enter copy number to KEEP (1-%zu, %s %zu%s), or 's' to skip: ",
           group_len, ACTION_PLURAL, group_len - 1, ACTION_NOTE);

    size_t keep_choice = 0;
    int rc = read_menu_choice(group_len, true, &keep_choice);
    if (rc == -1) {
        printf("\n-> Input ended (EOF). Stopping interactive prompts.\n\n");
        return false;
    }
    if (rc == 2) {
        printf("-> Skipped.\n\n");
        return true;
    }
    if (rc == 0) {
        printf("-> Invalid choice, skipped.\n\n");
        return true;
    }

    size_t keep_idx = keep_choice - 1;
    for (size_t k = 0; k < group_len; k++) {
        if (k == keep_idx) {
            continue;
        }
        const char *del_path = file_list_path(list, group[k]);
        if (delete_file_path(del_path) == 0) {
            printf("-> %s: %s\n", ACTION_PAST, del_path);
            *bytes_freed += size;
        } else {
            printf("-> Error: %s %s\n", ACTION_FAIL, del_path);
        }
    }
    printf("\n");
    return true;
}

// Partitions a slice of candidates (all sharing the same size and hash) into
// byte-verified duplicate groups and prompts the user for each group.
// Returns false if EOF was encountered on stdin.
static bool verify_and_prompt_bucket(const FileList *list,
                                     const size_t *bucket,
                                     size_t bucket_len,
                                     uint64_t file_size,
                                     size_t *dup_groups,
                                     size_t *dup_files,
                                     uint64_t *bytes_freed) {
    if (bucket_len < 2) {
        return true;
    }

    long long known_size = (file_size <= (uint64_t)LLONG_MAX) ? (long long)file_size : -1;

    if (bucket_len == 2) {
        if (are_files_identical_sized(file_list_path(list, bucket[0]),
                                      file_list_path(list, bucket[1]),
                                      known_size)) {
            return handle_duplicate_group(list, bucket, 2, dup_groups, dup_files, bytes_freed);
        }
        return true;
    }

    bool *assigned = calloc(bucket_len, sizeof(bool));
    size_t *group = malloc(bucket_len * sizeof(size_t));
    if (!assigned || !group) {
        fprintf(stderr, "Error: Out of memory while verifying duplicate group.\n");
        free(assigned);
        free(group);
        return false;
    }

    bool keep_going = true;
    for (size_t a = 0; a < bucket_len && keep_going; a++) {
        if (assigned[a]) {
            continue;
        }
        assigned[a] = true;
        size_t group_len = 0;
        group[group_len++] = bucket[a];
        const char *ref_path = file_list_path(list, bucket[a]);

        for (size_t b = a + 1; b < bucket_len; b++) {
            if (assigned[b]) {
                continue;
            }
            if (are_files_identical_sized(ref_path, file_list_path(list, bucket[b]), known_size)) {
                assigned[b] = true;
                group[group_len++] = bucket[b];
            }
        }

        if (group_len >= 2) {
            keep_going = handle_duplicate_group(list, group, group_len,
                                                dup_groups, dup_files, bytes_freed);
        }
    }

    free(assigned);
    free(group);
    return keep_going;
}

static int run_dupfinder(const char *target_dir) {
    FileList list;
    file_list_init(&list);

    printf("Scanning folder: %s ...\n", target_dir);
    if (scan_directory(target_dir, &list) == 0) {
        fprintf(stderr, "Error: Could not open directory: %s\n", target_dir);
        file_list_free(&list);
        return 1;
    }

    printf("Discovered %zu file(s).\n\n", list.count);

    if (list.count < 2) {
        printf("Not enough files to check for duplicates.\n");
        file_list_free(&list);
        return 0;
    }

    // Tier 1: Sort all files by size (and path for deterministic order).
    g_sort_list = &list;
    qsort(list.files, list.count, sizeof(FileEntry), cmp_entries_by_size);

    size_t dup_groups = 0;
    size_t dup_files = 0;
    size_t skipped_empty = 0;
    uint64_t total_bytes_freed = 0;
    bool keep_going = true;

    printf("=== Starting Interactive Duplicate Analysis ===\n\n");

    size_t s = 0;
    while (s < list.count && keep_going) {
        uint64_t size = list.files[s].size;
        size_t s_end = s + 1;
        while (s_end < list.count && list.files[s_end].size == size) {
            s_end++;
        }

        // Skip 0-byte empty files: removing them frees 0 bytes and may break
        // placeholder files (like .gitkeep or empty config markers).
        if (size == 0) {
            skipped_empty += (s_end - s);
            s = s_end;
            continue;
        }

        size_t run_len = s_end - s;
        if (run_len < 2) {
            s = s_end;
            continue;
        }

        size_t *cand = malloc(run_len * sizeof(size_t));
        if (!cand) {
            fprintf(stderr, "Error: Out of memory.\n");
            file_list_free(&list);
            return 1;
        }

        // Deduplicate hard links within this size group before reading any bytes.
        size_t with_id_count = 0;
        size_t no_id_count = 0;
        size_t *no_id = malloc(run_len * sizeof(size_t));
        if (!no_id) {
            fprintf(stderr, "Error: Out of memory.\n");
            free(cand);
            file_list_free(&list);
            return 1;
        }

        for (size_t i = s; i < s_end; i++) {
            FileEntry *fe = &list.files[i];
            if (!(fe->flags & DF_ENTRY_HAS_ID)) {
                uint64_t dev = 0, ino = 0;
                if (get_file_identity(file_list_path(&list, i), &dev, &ino)) {
                    fe->dev = dev;
                    fe->ino = ino;
                    fe->flags |= DF_ENTRY_HAS_ID;
                }
            }
            if (fe->flags & DF_ENTRY_HAS_ID) {
                cand[with_id_count++] = i;
            } else {
                no_id[no_id_count++] = i;
            }
        }

        size_t unique_count = 0;
        if (with_id_count > 0) {
            g_sort_list = &list;
            qsort(cand, with_id_count, sizeof(size_t), cmp_idx_by_id);
            for (size_t i = 0; i < with_id_count; i++) {
                if (i == 0 ||
                    list.files[cand[i]].dev != list.files[cand[i - 1]].dev ||
                    list.files[cand[i]].ino != list.files[cand[i - 1]].ino) {
                    cand[unique_count++] = cand[i];
                }
            }
        }
        for (size_t i = 0; i < no_id_count; i++) {
            cand[unique_count++] = no_id[i];
        }
        free(no_id);

        if (unique_count < 2) {
            free(cand);
            s = s_end;
            continue;
        }

        // Tier 2: 4 KB partial hash filter.
        size_t hashed_count = 0;
        for (size_t i = 0; i < unique_count; i++) {
            size_t idx = cand[i];
            uint64_t h = 0;
            if (compute_partial_hash(file_list_path(&list, idx), &h)) {
                list.files[idx].partial_hash = h;
                list.files[idx].flags |= DF_ENTRY_HAS_PARTIAL;
                cand[hashed_count++] = idx;
            }
        }

        if (hashed_count < 2) {
            free(cand);
            s = s_end;
            continue;
        }

        g_sort_list = &list;
        qsort(cand, hashed_count, sizeof(size_t), cmp_idx_by_partial);

        size_t p = 0;
        while (p < hashed_count && keep_going) {
            uint64_t ph = list.files[cand[p]].partial_hash;
            size_t p_end = p + 1;
            while (p_end < hashed_count && list.files[cand[p_end]].partial_hash == ph) {
                p_end++;
            }

            size_t bucket_len = p_end - p;
            if (bucket_len < 2) {
                p = p_end;
                continue;
            }

            // Tier 3: Direct 64 KB compare for pairs or small files already fully
            // read during Tier 2; single-pass full hash + exact verify for 3+ larger files.
            if (bucket_len == 2 || size <= (uint64_t)PARTIAL_HASH_SIZE) {
                keep_going = verify_and_prompt_bucket(&list, cand + p, bucket_len, size,
                                                      &dup_groups, &dup_files, &total_bytes_freed);
            } else {
                size_t full_count = 0;
                size_t *full_cand = cand + p;
                for (size_t i = 0; i < bucket_len; i++) {
                    size_t idx = full_cand[i];
                    uint64_t fh = 0;
                    if (compute_full_hash(file_list_path(&list, idx), &fh)) {
                        list.files[idx].full_hash = fh;
                        list.files[idx].flags |= DF_ENTRY_HAS_FULL;
                        full_cand[full_count++] = idx;
                    }
                }

                if (full_count >= 2) {
                    g_sort_list = &list;
                    qsort(full_cand, full_count, sizeof(size_t), cmp_idx_by_full);

                    size_t f = 0;
                    while (f < full_count && keep_going) {
                        uint64_t fh = list.files[full_cand[f]].full_hash;
                        size_t f_end = f + 1;
                        while (f_end < full_count && list.files[full_cand[f_end]].full_hash == fh) {
                            f_end++;
                        }
                        if (f_end - f >= 2) {
                            keep_going = verify_and_prompt_bucket(&list, full_cand + f, f_end - f,
                                                                  size, &dup_groups, &dup_files,
                                                                  &total_bytes_freed);
                        }
                        f = f_end;
                    }
                }
            }

            p = p_end;
        }

        free(cand);
        s = s_end;
    }

    file_list_free(&list);

    char freed_str[32];
    format_bytes(total_bytes_freed, freed_str, sizeof(freed_str));

    if (dup_groups == 0 && keep_going) {
        printf("No duplicate files found.\n\n");
    }

    printf("========================================\n");
    printf("Scan Summary:\n");
    printf("  Duplicate groups detected: %zu\n", dup_groups);
    printf("  Extra duplicate files    : %zu\n", dup_files);
    if (skipped_empty > 0) {
        printf("  Empty files skipped      : %zu\n", skipped_empty);
    }
    printf("  Total disk space freed   : %s (%llu bytes)\n",
           freed_str, (unsigned long long)total_bytes_freed);
    printf("========================================\n");

    return 0;
}

#ifdef _WIN32
// When a user double-clicks dupfinder.exe (or drags a folder onto it), Windows
// creates a brand-new console window owned ONLY by this process. If we don't
// pause before returning, the window closes instantly before they can read it.
static void pause_if_own_console(void) {
    DWORD pids[2];
    if (GetConsoleProcessList(pids, 2) == 1) {
        printf("\nPress Enter to exit...");
        fflush(stdout);
        int c = getchar();
        (void)c;
    }
}
#endif

int main(int argc, char *argv[]) {
#ifdef _WIN32
    (void)argc;
    (void)argv;
    SetConsoleOutputCP(CP_UTF8);

    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv) {
        fprintf(stderr, "Error: Failed to parse command line arguments.\n");
        pause_if_own_console();
        return 1;
    }

    char *utf8_dir = NULL;
    if (wargc == 1) {
        // No folder given (user double-clicked the .exe) -> show folder popup!
        printf("Opening folder selector...\n");
        utf8_dir = pick_folder_dialog();
        LocalFree(wargv);
        if (!utf8_dir) {
            printf("No folder selected. Exiting.\n");
            pause_if_own_console();
            return 0;
        }
    } else if (wargc == 2) {
        // Folder passed via drag-and-drop OR command line.
        utf8_dir = wide_to_utf8(wargv[1]);
        LocalFree(wargv);
        if (!utf8_dir) {
            fprintf(stderr, "Error: Failed to convert folder path to UTF-8.\n");
            pause_if_own_console();
            return 1;
        }
    } else {
        fprintf(stderr, "Usage: dupfinder <folder-path>\n");
        fprintf(stderr, "Tip: Double-click dupfinder.exe or drag a folder onto it.\n");
        LocalFree(wargv);
        pause_if_own_console();
        return 1;
    }

    int rc = run_dupfinder(utf8_dir);
    free(utf8_dir);
    pause_if_own_console();
    return rc;
#else
    if (argc != 2) {
        fprintf(stderr, "Usage: dupfinder <folder-path>\n");
        fprintf(stderr, "Example: dupfinder .\n");
        return 1;
    }

    return run_dupfinder(argv[1]);
#endif
}
