#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include "comparator.h"
#include "scanner.h"

// Reads a menu choice in [1, 3].
// Returns 1-3 for valid selection, 0 for invalid input, or -1 on EOF.
static int read_choice(void) {
    char buf[32];
    if (!fgets(buf, sizeof(buf), stdin)) {
        return -1;
    }

    // Discard remainder of line if input exceeded buffer
    if (strchr(buf, '\n') == NULL) {
        int c;
        while ((c = getchar()) != '\n' && c != EOF) {
        }
        return 0;
    }

    char *end = NULL;
    errno = 0;
    long val = strtol(buf, &end, 10);
    if (errno != 0 || end == buf) {
        return 0;
    }

    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') {
        end++;
    }
    if (*end != '\0' || val < 1 || val > 3) {
        return 0;
    }

    return (int)val;
}

int main(int argc, char *argv[]) {
    if (argc != 2) {
        fprintf(stderr, "Usage: dupfinder <folder-path>\n");
        fprintf(stderr, "Example: dupfinder .\n");
        return 1;
    }

    const char *target_dir = argv[1];
    FileList *list = malloc(sizeof(*list));
    if (!list) {
        fprintf(stderr, "Error: Out of memory.\n");
        return 1;
    }

    printf("Scanning folder: %s ...\n", target_dir);
    if (scan_directory(target_dir, list) == 0) {
        fprintf(stderr, "Error: Could not open directory: %s\n", target_dir);
        free(list);
        return 1;
    }

    printf("Discovered %d file(s).\n\n", list->count);

    if (list->count < 2) {
        printf("Not enough files to check for duplicates.\n");
        free(list);
        return 0;
    }

    // Array to track if a file was deleted during this run
    bool deleted[MAX_FILES] = { false };
    int duplicates_found = 0;
    long long total_bytes_freed = 0;
    bool eof_reached = false;

    printf("=== Starting Interactive Duplicate Analysis ===\n\n");

    for (int i = 0; i < list->count && !eof_reached; i++) {
        if (deleted[i]) continue;

        for (int j = i + 1; j < list->count && !eof_reached; j++) {
            if (deleted[j]) continue;

            // Skip hard links referencing the same underlying file
            if (list->files[i].has_file_id && list->files[j].has_file_id &&
                list->files[i].dev == list->files[j].dev &&
                list->files[i].ino == list->files[j].ino) {
                continue;
            }

            // Size check first
            if (list->files[i].size == list->files[j].size) {
                // Byte-by-byte comparison
                if (are_files_identical(list->files[i].path, list->files[j].path)) {
                    duplicates_found++;
                    printf("----------------------------------------\n");
                    printf("[DUPLICATE FOUND]\n");
                    printf("  [1] %s (%lld bytes)\n", list->files[i].path, list->files[i].size);
                    printf("  [2] %s (%lld bytes)\n", list->files[j].path, list->files[j].size);
                    printf("Actions:\n");
                    printf("  1. Delete [2] (Keep [1])\n");
                    printf("  2. Delete [1] (Keep [2])\n");
                    printf("  3. Skip (Keep both)\n");
                    printf("Enter choice (1-3): ");

                    int choice = read_choice();
                    if (choice == -1) {
                        printf("\n-> Input ended (EOF). Stopping interactive prompts.\n\n");
                        eof_reached = true;
                        break;
                    }

                    if (choice == 1) {
                        if (remove(list->files[j].path) == 0) {
                            printf("-> Deleted: %s\n", list->files[j].path);
                            deleted[j] = true;
                            total_bytes_freed += list->files[j].size;
                        } else {
                            printf("-> Error: Failed to delete %s\n", list->files[j].path);
                        }
                    } else if (choice == 2) {
                        if (remove(list->files[i].path) == 0) {
                            printf("-> Deleted: %s\n", list->files[i].path);
                            deleted[i] = true;
                            total_bytes_freed += list->files[i].size;
                            printf("\n");
                            break; // File i is gone, stop comparing it against others
                        } else {
                            printf("-> Error: Failed to delete %s\n", list->files[i].path);
                        }
                    } else if (choice == 3) {
                        printf("-> Skipped.\n");
                    } else {
                        printf("-> Invalid choice, skipped.\n");
                    }
                    printf("\n");
                }
            }
        }
    }

    free(list);

    printf("========================================\n");
    printf("Scan Summary:\n");
    printf("  Duplicate pairs detected : %d\n", duplicates_found);
    printf("  Total disk space freed   : %lld bytes (%.2f KB)\n",
           total_bytes_freed, total_bytes_freed / 1024.0);
    printf("========================================\n");

    return 0;
}
