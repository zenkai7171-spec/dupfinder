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

typedef struct {
    size_t dir_a;
    size_t dir_b;
} SkippedFolderPair;

typedef struct {
    SkippedFolderPair *items;
    size_t count;
    size_t cap;
} SkippedFolderList;

typedef struct {
    size_t *indices;
    size_t len;
    size_t depth;
} FolderGroup;

typedef struct {
    size_t *dir_file_off;
    size_t *dir_file_cnt;
    size_t *dir_files;
    size_t *dir_sub_off;
    size_t *dir_sub_cnt;
    size_t *dir_subs;
} DirTreeIndex;

// ---- Small string / path helpers ----

static const char *path_basename(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *bslash = strrchr(path, '\\');
    const char *last = slash;
    if (bslash && (!last || bslash > last)) {
        last = bslash;
    }
    return last ? (last + 1) : path;
}

// Returns the relative path of file_idx inside ancestor_dir_idx.
static const char *file_rel_to_dir(const FileList *list, size_t file_idx, size_t ancestor_dir_idx) {
    const char *fp = file_list_path(list, file_idx);
    size_t base_len = list->dirs[ancestor_dir_idx].path_len;
    const char *rel = fp + base_len;
    while (*rel == '/' || *rel == '\\') {
        rel++;
    }
    return rel;
}

static bool is_dir_ancestor_or_same(const FileList *list, size_t maybe_anc, size_t dir_idx) {
    size_t cur = dir_idx;
    while (cur != SIZE_MAX) {
        if (cur == maybe_anc) {
            return true;
        }
        cur = list->dirs[cur].parent_idx;
    }
    return false;
}

static bool rel_paths_equal(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a == '\\') ? '/' : *a;
        char cb = (*b == '\\') ? '/' : *b;
        if (ca != cb) {
            return false;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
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

// ---- qsort comparators ----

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

static int cmp_dir_by_stats(const void *a, const void *b) {
    size_t ia = *(const size_t *)a;
    size_t ib = *(const size_t *)b;
    const DirEntry *da = &g_sort_list->dirs[ia];
    const DirEntry *db = &g_sort_list->dirs[ib];
    if (da->total_files < db->total_files) return -1;
    if (da->total_files > db->total_files) return 1;
    if (da->total_size < db->total_size) return -1;
    if (da->total_size > db->total_size) return 1;
    return strcmp(file_list_dir_path(g_sort_list, ia), file_list_dir_path(g_sort_list, ib));
}

static int cmp_dir_by_tree_hash(const void *a, const void *b) {
    size_t ia = *(const size_t *)a;
    size_t ib = *(const size_t *)b;
    const DirEntry *da = &g_sort_list->dirs[ia];
    const DirEntry *db = &g_sort_list->dirs[ib];
    if (da->total_files < db->total_files) return -1;
    if (da->total_files > db->total_files) return 1;
    if (da->total_size < db->total_size) return -1;
    if (da->total_size > db->total_size) return 1;
    if (da->tree_hash < db->tree_hash) return -1;
    if (da->tree_hash > db->tree_hash) return 1;
    return strcmp(file_list_dir_path(g_sort_list, ia), file_list_dir_path(g_sort_list, ib));
}

static int cmp_file_idx_by_name(const void *a, const void *b) {
    size_t ia = *(const size_t *)a;
    size_t ib = *(const size_t *)b;
    return strcmp(path_basename(file_list_path(g_sort_list, ia)),
                  path_basename(file_list_path(g_sort_list, ib)));
}

static int cmp_dir_idx_by_name(const void *a, const void *b) {
    size_t ia = *(const size_t *)a;
    size_t ib = *(const size_t *)b;
    return strcmp(path_basename(file_list_dir_path(g_sort_list, ia)),
                  path_basename(file_list_dir_path(g_sort_list, ib)));
}

static int cmp_folder_groups_by_depth(const void *a, const void *b) {
    const FolderGroup *ga = (const FolderGroup *)a;
    const FolderGroup *gb = (const FolderGroup *)b;
    if (ga->depth < gb->depth) return -1;
    if (ga->depth > gb->depth) return 1;
    return strcmp(file_list_dir_path(g_sort_list, ga->indices[0]),
                  file_list_dir_path(g_sort_list, gb->indices[0]));
}

// ---- Skipped folder pair helpers ----

static void skipped_add(SkippedFolderList *s, size_t dir_a, size_t dir_b) {
    if (s->count == s->cap) {
        size_t new_cap = (s->cap == 0) ? 16 : s->cap * 2;
        SkippedFolderPair *grown = realloc(s->items, new_cap * sizeof(SkippedFolderPair));
        if (!grown) {
            return;
        }
        s->items = grown;
        s->cap = new_cap;
    }
    s->items[s->count].dir_a = dir_a;
    s->items[s->count].dir_b = dir_b;
    s->count++;
}

static bool is_same_skipped_folder_copy(const FileList *list,
                                        const SkippedFolderList *skipped,
                                        size_t file_a,
                                        size_t file_b) {
    size_t da = list->files[file_a].dir_idx;
    size_t db = list->files[file_b].dir_idx;
    for (size_t i = 0; i < skipped->count; i++) {
        size_t sa = skipped->items[i].dir_a;
        size_t sb = skipped->items[i].dir_b;
        if (is_dir_ancestor_or_same(list, sa, da) && is_dir_ancestor_or_same(list, sb, db)) {
            if (rel_paths_equal(file_rel_to_dir(list, file_a, sa),
                                file_rel_to_dir(list, file_b, sb))) {
                return true;
            }
        } else if (is_dir_ancestor_or_same(list, sb, da) && is_dir_ancestor_or_same(list, sa, db)) {
            if (rel_paths_equal(file_rel_to_dir(list, file_a, sb),
                                file_rel_to_dir(list, file_b, sa))) {
                return true;
            }
        }
    }
    return false;
}

// ---- Menu input helper ----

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

// ---- Directory tree index helpers (for fast duplicate folder detection) ----

static void dir_tree_index_free(DirTreeIndex *idx) {
    free(idx->dir_file_off);
    free(idx->dir_file_cnt);
    free(idx->dir_files);
    free(idx->dir_sub_off);
    free(idx->dir_sub_cnt);
    free(idx->dir_subs);
    memset(idx, 0, sizeof(*idx));
}

static bool dir_tree_index_build(const FileList *list, DirTreeIndex *idx) {
    size_t dc = list->dir_count;
    memset(idx, 0, sizeof(*idx));

    idx->dir_file_off = calloc(dc, sizeof(size_t));
    idx->dir_file_cnt = calloc(dc, sizeof(size_t));
    idx->dir_sub_off  = calloc(dc, sizeof(size_t));
    idx->dir_sub_cnt  = calloc(dc, sizeof(size_t));
    idx->dir_files    = (list->count > 0) ? malloc(list->count * sizeof(size_t)) : NULL;
    idx->dir_subs     = (dc > 1) ? malloc((dc - 1) * sizeof(size_t)) : NULL;

    if (!idx->dir_file_off || !idx->dir_file_cnt ||
        !idx->dir_sub_off  || !idx->dir_sub_cnt  ||
        (list->count > 0 && !idx->dir_files) ||
        (dc > 1 && !idx->dir_subs)) {
        dir_tree_index_free(idx);
        return false;
    }

    for (size_t i = 0; i < list->count; i++) {
        idx->dir_file_cnt[list->files[i].dir_idx]++;
    }
    for (size_t d = 1; d < dc; d++) {
        idx->dir_sub_cnt[list->dirs[d].parent_idx]++;
    }

    size_t f_off = 0;
    size_t s_off = 0;
    for (size_t d = 0; d < dc; d++) {
        idx->dir_file_off[d] = f_off;
        f_off += idx->dir_file_cnt[d];
        idx->dir_sub_off[d] = s_off;
        s_off += idx->dir_sub_cnt[d];
    }

    size_t *f_cur = calloc(dc, sizeof(size_t));
    size_t *s_cur = calloc(dc, sizeof(size_t));
    if (!f_cur || !s_cur) {
        free(f_cur);
        free(s_cur);
        dir_tree_index_free(idx);
        return false;
    }

    for (size_t i = 0; i < list->count; i++) {
        size_t d = list->files[i].dir_idx;
        idx->dir_files[idx->dir_file_off[d] + f_cur[d]++] = i;
    }
    for (size_t d = 1; d < dc; d++) {
        size_t p = list->dirs[d].parent_idx;
        idx->dir_subs[idx->dir_sub_off[p] + s_cur[p]++] = d;
    }

    free(f_cur);
    free(s_cur);
    return true;
}

static bool ensure_file_id(FileList *list, size_t idx) {
    FileEntry *fe = &list->files[idx];
    if (fe->flags & DF_ENTRY_HAS_ID) {
        return true;
    }
    uint64_t dev = 0, ino = 0;
    if (get_file_identity(file_list_path(list, idx), &dev, &ino)) {
        fe->dev = dev;
        fe->ino = ino;
        fe->flags |= DF_ENTRY_HAS_ID;
        return true;
    }
    return false;
}

// Verifies byte-by-byte that two folders have the exact same tree structure,
// filenames, file sizes, and contents — and do NOT share hard-linked inodes.
static bool are_folders_identical(FileList *list,
                                  const DirTreeIndex *idx,
                                  size_t dir_a,
                                  size_t dir_b) {
    if (is_dir_ancestor_or_same(list, dir_a, dir_b) ||
        is_dir_ancestor_or_same(list, dir_b, dir_a)) {
        return false;
    }

    if (list->dirs[dir_a].total_files != list->dirs[dir_b].total_files ||
        list->dirs[dir_a].total_size  != list->dirs[dir_b].total_size  ||
        idx->dir_file_cnt[dir_a]      != idx->dir_file_cnt[dir_b]      ||
        idx->dir_sub_cnt[dir_a]       != idx->dir_sub_cnt[dir_b]) {
        return false;
    }

    size_t fc = idx->dir_file_cnt[dir_a];
    for (size_t k = 0; k < fc; k++) {
        size_t fa = idx->dir_files[idx->dir_file_off[dir_a] + k];
        size_t fb = idx->dir_files[idx->dir_file_off[dir_b] + k];
        const char *pa = file_list_path(list, fa);
        const char *pb = file_list_path(list, fb);

        if (strcmp(path_basename(pa), path_basename(pb)) != 0) {
            return false;
        }
        if (list->files[fa].size != list->files[fb].size) {
            return false;
        }
        if (ensure_file_id(list, fa) && ensure_file_id(list, fb) &&
            list->files[fa].dev == list->files[fb].dev &&
            list->files[fa].ino == list->files[fb].ino) {
            // Hard link to the same underlying file — removing one frees 0 bytes.
            return false;
        }

        uint64_t fsize = list->files[fa].size;
        if (fsize > 0) {
            long long known = (fsize <= (uint64_t)LLONG_MAX) ? (long long)fsize : -1;
            if (!are_files_identical_sized(pa, pb, known)) {
                return false;
            }
        }
    }

    size_t sc = idx->dir_sub_cnt[dir_a];
    for (size_t k = 0; k < sc; k++) {
        size_t sa = idx->dir_subs[idx->dir_sub_off[dir_a] + k];
        size_t sb = idx->dir_subs[idx->dir_sub_off[dir_b] + k];
        if (strcmp(path_basename(file_list_dir_path(list, sa)),
                   path_basename(file_list_dir_path(list, sb))) != 0) {
            return false;
        }
        if (!are_folders_identical(list, idx, sa, sb)) {
            return false;
        }
    }

    return true;
}

static void mark_folder_subtree_removed(FileList *list, size_t root_dir) {
    list->dirs[root_dir].removed = true;
    // Because children always appear after their parent in DFS order,
    // a single forward pass marks every descendant folder.
    for (size_t d = root_dir + 1; d < list->dir_count; d++) {
        size_t p = list->dirs[d].parent_idx;
        if (p != SIZE_MAX && list->dirs[p].removed) {
            list->dirs[d].removed = true;
        }
    }
}

static void mark_folder_subtree_handled(const FileList *list, bool *handled, size_t root_dir) {
    handled[root_dir] = true;
    for (size_t d = root_dir + 1; d < list->dir_count; d++) {
        size_t p = list->dirs[d].parent_idx;
        if (p != SIZE_MAX && handled[p]) {
            handled[d] = true;
        }
    }
}

static bool handle_duplicate_folder_group(FileList *list,
                                          const size_t *group,
                                          size_t group_len,
                                          SkippedFolderList *skipped,
                                          size_t *dup_groups,
                                          size_t *dup_files,
                                          size_t *dup_folders,
                                          uint64_t *bytes_freed) {
    size_t file_count = list->dirs[group[0]].total_files;
    uint64_t total_size = list->dirs[group[0]].total_size;
    char size_str[32];
    format_bytes(total_size, size_str, sizeof(size_str));

    (*dup_groups)++;
    (*dup_folders) += (group_len - 1);
    (*dup_files) += file_count * (group_len - 1);

    printf("----------------------------------------\n");
    if (group_len == 2) {
        const char *p1 = file_list_dir_path(list, group[0]);
        const char *p2 = file_list_dir_path(list, group[1]);
        printf("[DUPLICATE FOLDER] (%zu file(s), %s each)\n", file_count, size_str);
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
            skipped_add(skipped, group[0], group[1]);
            return true;
        }

        if (choice == 1) {
            if (delete_folder_path(p2) == 0) {
                printf("-> %s (whole folder): %s\n", ACTION_PAST, p2);
                mark_folder_subtree_removed(list, group[1]);
                *bytes_freed += total_size;
            } else {
                printf("-> Error: %s %s\n", ACTION_FAIL, p2);
            }
        } else if (choice == 2) {
            if (delete_folder_path(p1) == 0) {
                printf("-> %s (whole folder): %s\n", ACTION_PAST, p1);
                mark_folder_subtree_removed(list, group[0]);
                *bytes_freed += total_size;
            } else {
                printf("-> Error: %s %s\n", ACTION_FAIL, p1);
            }
        } else {
            printf("-> Skipped.\n");
            skipped_add(skipped, group[0], group[1]);
        }
        printf("\n");
        return true;
    }

    printf("[DUPLICATE FOLDER GROUP] (%zu identical folders, %zu file(s), %s each)\n",
           group_len, file_count, size_str);
    for (size_t k = 0; k < group_len; k++) {
        printf("  [%zu] %s\n", k + 1, file_list_dir_path(list, group[k]));
    }
    printf("Enter folder number to KEEP (1-%zu, %s %zu%s), or 's' to skip: ",
           group_len, ACTION_PLURAL, group_len - 1, ACTION_NOTE);

    size_t keep_choice = 0;
    int rc = read_menu_choice(group_len, true, &keep_choice);
    if (rc == -1) {
        printf("\n-> Input ended (EOF). Stopping interactive prompts.\n\n");
        return false;
    }
    if (rc == 2 || rc == 0) {
        printf("%s\n\n", (rc == 2) ? "-> Skipped." : "-> Invalid choice, skipped.");
        for (size_t a = 0; a < group_len; a++) {
            for (size_t b = a + 1; b < group_len; b++) {
                skipped_add(skipped, group[a], group[b]);
            }
        }
        return true;
    }

    size_t keep_idx = keep_choice - 1;
    for (size_t k = 0; k < group_len; k++) {
        if (k == keep_idx) {
            continue;
        }
        const char *del_path = file_list_dir_path(list, group[k]);
        if (delete_folder_path(del_path) == 0) {
            printf("-> %s (whole folder): %s\n", ACTION_PAST, del_path);
            mark_folder_subtree_removed(list, group[k]);
            *bytes_freed += total_size;
        } else {
            printf("-> Error: %s %s\n", ACTION_FAIL, del_path);
        }
    }
    printf("\n");
    return true;
}

// Detects and prompts for 100% identical folders BEFORE individual files, so
// copied folders can be moved to the Recycle Bin in a single keypress.
static bool detect_duplicate_folders(FileList *list,
                                     SkippedFolderList *skipped,
                                     size_t *dup_groups,
                                     size_t *dup_files,
                                     size_t *dup_folders,
                                     uint64_t *bytes_freed) {
    size_t dc = list->dir_count;
    if (dc < 3) {
        return true; // Need root + at least 2 subfolders.
    }

    // Step 1: Roll up file counts, total sizes, and incomplete flags bottom-up.
    // DFS scan guarantees children always have a larger index than their parent.
    for (size_t d = dc; d-- > 1;) {
        size_t p = list->dirs[d].parent_idx;
        list->dirs[p].total_files += list->dirs[d].total_files;
        list->dirs[p].total_size  += list->dirs[d].total_size;
        if (list->dirs[d].incomplete) {
            list->dirs[p].incomplete = true;
        }
    }

    // Step 2: Find candidate subfolders sharing (total_files, total_size).
    size_t *cand = malloc((dc - 1) * sizeof(size_t));
    bool *need_hash = calloc(dc, sizeof(bool));
    if (!cand || !need_hash) {
        free(cand);
        free(need_hash);
        return true;
    }

    size_t cand_count = 0;
    for (size_t d = 1; d < dc; d++) {
        if (list->dirs[d].total_files > 0 && !list->dirs[d].incomplete) {
            cand[cand_count++] = d;
        }
    }

    if (cand_count < 2) {
        free(cand);
        free(need_hash);
        return true;
    }

    g_sort_list = list;
    qsort(cand, cand_count, sizeof(size_t), cmp_dir_by_stats);

    size_t any_candidate = 0;
    size_t s = 0;
    while (s < cand_count) {
        size_t s_end = s + 1;
        while (s_end < cand_count &&
               list->dirs[cand[s_end]].total_files == list->dirs[cand[s]].total_files &&
               list->dirs[cand[s_end]].total_size  == list->dirs[cand[s]].total_size) {
            s_end++;
        }
        if (s_end - s >= 2) {
            for (size_t k = s; k < s_end; k++) {
                need_hash[cand[k]] = true;
                any_candidate++;
            }
        }
        s = s_end;
    }

    if (any_candidate < 2) {
        free(cand);
        free(need_hash);
        return true;
    }

    // Mark every descendant of candidate folders so we can compute tree hashes bottom-up.
    for (size_t d = 1; d < dc; d++) {
        size_t p = list->dirs[d].parent_idx;
        if (p != SIZE_MAX && need_hash[p]) {
            need_hash[d] = true;
        }
    }

    // Step 3: Hash files inside candidate folders (cached on FileEntry for Tier 3 reuse).
    for (size_t i = 0; i < list->count; i++) {
        FileEntry *fe = &list->files[i];
        if (!need_hash[fe->dir_idx] || (fe->flags & DF_ENTRY_HAS_FULL)) {
            continue;
        }
        uint64_t fh = 0;
        if (compute_full_hash(file_list_path(list, i), &fh)) {
            fe->full_hash = fh;
            fe->flags |= DF_ENTRY_HAS_FULL;
        } else {
            list->dirs[fe->dir_idx].incomplete = true;
        }
    }

    // Propagate any read failures upward so no partial folder is ever removed.
    for (size_t d = dc; d-- > 1;) {
        if (list->dirs[d].incomplete) {
            list->dirs[list->dirs[d].parent_idx].incomplete = true;
        }
    }

    DirTreeIndex idx;
    if (!dir_tree_index_build(list, &idx)) {
        free(cand);
        free(need_hash);
        return true;
    }

    // Step 4: Compute deterministic tree hash for each complete candidate folder bottom-up.
    g_sort_list = list;
    for (size_t d = dc; d-- > 1;) {
        if (!need_hash[d] || list->dirs[d].incomplete) {
            continue;
        }

        size_t fc = idx.dir_file_cnt[d];
        size_t sc = idx.dir_sub_cnt[d];
        size_t *fslice = idx.dir_files + idx.dir_file_off[d];
        size_t *sslice = idx.dir_subs  + idx.dir_sub_off[d];

        if (fc > 1) {
            qsort(fslice, fc, sizeof(size_t), cmp_file_idx_by_name);
        }
        if (sc > 1) {
            qsort(sslice, sc, sizeof(size_t), cmp_dir_idx_by_name);
        }

        DfHashState hs;
        df_hash_init(&hs);

        uint64_t meta[4] = {
            (uint64_t)list->dirs[d].total_files,
            list->dirs[d].total_size,
            (uint64_t)fc,
            (uint64_t)sc
        };
        df_hash_update(&hs, meta, sizeof(meta));

        for (size_t k = 0; k < fc; k++) {
            size_t fi = fslice[k];
            const char *name = path_basename(file_list_path(list, fi));
            uint64_t nlen = (uint64_t)strlen(name);
            unsigned char tag = 'F';
            df_hash_update(&hs, &tag, 1);
            df_hash_update(&hs, &nlen, sizeof(nlen));
            df_hash_update(&hs, name, (size_t)nlen);
            df_hash_update(&hs, &list->files[fi].size, sizeof(uint64_t));
            df_hash_update(&hs, &list->files[fi].full_hash, sizeof(uint64_t));
        }

        for (size_t k = 0; k < sc; k++) {
            size_t si = sslice[k];
            const char *name = path_basename(file_list_dir_path(list, si));
            uint64_t nlen = (uint64_t)strlen(name);
            uint64_t sub_meta[3] = {
                (uint64_t)list->dirs[si].total_files,
                list->dirs[si].total_size,
                list->dirs[si].tree_hash
            };
            unsigned char tag = 'D';
            df_hash_update(&hs, &tag, 1);
            df_hash_update(&hs, &nlen, sizeof(nlen));
            df_hash_update(&hs, name, (size_t)nlen);
            df_hash_update(&hs, sub_meta, sizeof(sub_meta));
        }

        list->dirs[d].tree_hash = df_hash_digest(&hs);
    }

    // Step 5: Collect groups sharing (total_files, total_size, tree_hash).
    size_t eligible = 0;
    for (size_t d = 1; d < dc; d++) {
        if (need_hash[d] && !list->dirs[d].incomplete && list->dirs[d].total_files > 0) {
            cand[eligible++] = d;
        }
    }

    FolderGroup *groups = NULL;
    size_t group_count = 0;
    size_t group_cap = 0;

    if (eligible >= 2) {
        g_sort_list = list;
        qsort(cand, eligible, sizeof(size_t), cmp_dir_by_tree_hash);

        size_t t = 0;
        while (t < eligible) {
            size_t t_end = t + 1;
            while (t_end < eligible &&
                   list->dirs[cand[t_end]].total_files == list->dirs[cand[t]].total_files &&
                   list->dirs[cand[t_end]].total_size  == list->dirs[cand[t]].total_size  &&
                   list->dirs[cand[t_end]].tree_hash   == list->dirs[cand[t]].tree_hash) {
                t_end++;
            }

            if (t_end - t >= 2) {
                if (group_count == group_cap) {
                    size_t new_cap = (group_cap == 0) ? 16 : group_cap * 2;
                    FolderGroup *grown = realloc(groups, new_cap * sizeof(FolderGroup));
                    if (!grown) {
                        break;
                    }
                    groups = grown;
                    group_cap = new_cap;
                }
                size_t len = t_end - t;
                size_t *slice = malloc(len * sizeof(size_t));
                if (!slice) {
                    break;
                }
                memcpy(slice, cand + t, len * sizeof(size_t));
                size_t min_depth = list->dirs[slice[0]].depth;
                for (size_t k = 1; k < len; k++) {
                    if (list->dirs[slice[k]].depth < min_depth) {
                        min_depth = list->dirs[slice[k]].depth;
                    }
                }
                groups[group_count].indices = slice;
                groups[group_count].len = len;
                groups[group_count].depth = min_depth;
                group_count++;
            }
            t = t_end;
        }
    }

    // Sort shallowest folders first so parent folders (e.g. batch_unlock.res) are
    // handled ONCE instead of prompting for each child subfolder (btns, imgs).
    bool keep_going = true;
    bool *handled = calloc(dc, sizeof(bool));
    if (handled && group_count > 0) {
        g_sort_list = list;
        qsort(groups, group_count, sizeof(FolderGroup), cmp_folder_groups_by_depth);

        for (size_t gi = 0; gi < group_count && keep_going; gi++) {
            size_t len = groups[gi].len;
            size_t *members = groups[gi].indices;
            bool *assigned = calloc(len, sizeof(bool));
            size_t *verified = malloc(len * sizeof(size_t));
            if (!assigned || !verified) {
                free(assigned);
                free(verified);
                continue;
            }

            for (size_t a = 0; a < len && keep_going; a++) {
                if (assigned[a] || handled[members[a]]) {
                    continue;
                }
                assigned[a] = true;
                size_t vlen = 0;
                verified[vlen++] = members[a];

                for (size_t b = a + 1; b < len; b++) {
                    if (assigned[b] || handled[members[b]]) {
                        continue;
                    }
                    if (are_folders_identical(list, &idx, members[a], members[b])) {
                        assigned[b] = true;
                        verified[vlen++] = members[b];
                    }
                }

                if (vlen >= 2) {
                    for (size_t k = 0; k < vlen; k++) {
                        mark_folder_subtree_handled(list, handled, verified[k]);
                    }
                    keep_going = handle_duplicate_folder_group(list, verified, vlen, skipped,
                                                               dup_groups, dup_files, dup_folders,
                                                               bytes_freed);
                }
            }

            free(assigned);
            free(verified);
        }
    }

    // Mark every file inside a removed folder so individual analysis skips them.
    for (size_t i = 0; i < list->count; i++) {
        if (list->dirs[list->files[i].dir_idx].removed) {
            list->files[i].flags |= DF_ENTRY_DELETED;
        }
    }

    for (size_t gi = 0; gi < group_count; gi++) {
        free(groups[gi].indices);
    }
    free(groups);
    free(handled);
    dir_tree_index_free(&idx);
    free(cand);
    free(need_hash);
    return keep_going;
}

// ---- Individual duplicate file prompting ----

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

// Checks whether a verified group consists entirely of copies inside a skipped
// duplicate folder pair (so we don't re-prompt every single file one by one).
static bool group_is_inside_skipped_folders(const FileList *list,
                                            const SkippedFolderList *skipped,
                                            const size_t *group,
                                            size_t group_len) {
    if (skipped->count == 0) {
        return false;
    }
    for (size_t a = 0; a < group_len; a++) {
        for (size_t b = a + 1; b < group_len; b++) {
            if (!is_same_skipped_folder_copy(list, skipped, group[a], group[b])) {
                return false;
            }
        }
    }
    return true;
}

// Partitions a slice of candidates (all sharing the same size and hash) into
// byte-verified duplicate groups and prompts the user for each group.
// Returns false if EOF was encountered on stdin.
static bool verify_and_prompt_bucket(const FileList *list,
                                     const SkippedFolderList *skipped,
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
        if (is_same_skipped_folder_copy(list, skipped, bucket[0], bucket[1])) {
            return true;
        }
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

        if (group_len >= 2 && !group_is_inside_skipped_folders(list, skipped, group, group_len)) {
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

    printf("Discovered %zu file(s) in %zu folder(s).\n\n", list.count, list.dir_count);

    if (list.count < 2) {
        printf("Not enough files to check for duplicates.\n");
        file_list_free(&list);
        return 0;
    }

    size_t dup_groups = 0;
    size_t dup_folders = 0;
    size_t dup_files = 0;
    size_t skipped_empty = 0;
    uint64_t total_bytes_freed = 0;
    SkippedFolderList skipped = { NULL, 0, 0 };

    printf("=== Starting Interactive Duplicate Analysis ===\n\n");

    // Step 1: Detect 100% identical folders FIRST so entire copied folders can
    // be removed in a single choice instead of file by file.
    bool keep_going = detect_duplicate_folders(&list, &skipped, &dup_groups,
                                               &dup_files, &dup_folders, &total_bytes_freed);

    // Step 2: Sort remaining files by size (and path for deterministic order).
    g_sort_list = &list;
    qsort(list.files, list.count, sizeof(FileEntry), cmp_entries_by_size);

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
            for (size_t i = s; i < s_end; i++) {
                if (!(list.files[i].flags & DF_ENTRY_DELETED)) {
                    skipped_empty++;
                }
            }
            s = s_end;
            continue;
        }

        size_t run_len = s_end - s;
        if (run_len < 2) {
            s = s_end;
            continue;
        }

        size_t *cand = malloc(run_len * sizeof(size_t));
        size_t *no_id = malloc(run_len * sizeof(size_t));
        if (!cand || !no_id) {
            fprintf(stderr, "Error: Out of memory.\n");
            free(cand);
            free(no_id);
            free(skipped.items);
            file_list_free(&list);
            return 1;
        }

        // Deduplicate hard links within this size group before reading any bytes.
        size_t with_id_count = 0;
        size_t no_id_count = 0;

        for (size_t i = s; i < s_end; i++) {
            FileEntry *fe = &list.files[i];
            if (fe->flags & DF_ENTRY_DELETED) {
                continue;
            }
            if (ensure_file_id(&list, i)) {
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

        // Tier 2: 4 KB partial hash filter (reuse full_hash if already computed for folder check).
        size_t hashed_count = 0;
        for (size_t i = 0; i < unique_count; i++) {
            size_t idx = cand[i];
            if (list.files[idx].flags & DF_ENTRY_HAS_FULL) {
                list.files[idx].partial_hash = list.files[idx].full_hash;
                list.files[idx].flags |= DF_ENTRY_HAS_PARTIAL;
                cand[hashed_count++] = idx;
                continue;
            }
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
                keep_going = verify_and_prompt_bucket(&list, &skipped, cand + p, bucket_len, size,
                                                      &dup_groups, &dup_files, &total_bytes_freed);
            } else {
                size_t full_count = 0;
                size_t *full_cand = cand + p;
                for (size_t i = 0; i < bucket_len; i++) {
                    size_t idx = full_cand[i];
                    if (list.files[idx].flags & DF_ENTRY_HAS_FULL) {
                        full_cand[full_count++] = idx;
                        continue;
                    }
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
                            keep_going = verify_and_prompt_bucket(&list, &skipped,
                                                                  full_cand + f, f_end - f,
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

    free(skipped.items);
    file_list_free(&list);

    char freed_str[32];
    format_bytes(total_bytes_freed, freed_str, sizeof(freed_str));

    if (dup_groups == 0 && keep_going) {
        printf("No duplicate files found.\n\n");
    }

    printf("========================================\n");
    printf("Scan Summary:\n");
    printf("  Duplicate groups detected: %zu\n", dup_groups);
    if (dup_folders > 0) {
        printf("  Duplicate folders found  : %zu\n", dup_folders);
    }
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
