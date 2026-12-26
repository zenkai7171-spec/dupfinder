#ifndef COMPARATOR_H
#define COMPARATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PARTIAL_HASH_SIZE 4096U  // 4 KB quick fingerprint
#define IO_CHUNK_SIZE     65536U // 64 KB sequential read buffer

// Public streaming XXH64 hash state (reused for both file and folder hashing).
typedef struct {
    uint64_t total_len;
    uint64_t v1;
    uint64_t v2;
    uint64_t v3;
    uint64_t v4;
    unsigned char mem[32];
    size_t memsize;
} DfHashState;

void df_hash_init(DfHashState *s);
void df_hash_update(DfHashState *s, const void *data, size_t len);
uint64_t df_hash_digest(const DfHashState *s);

// Returns the size of a file in bytes, or -1 if the file cannot be accessed.
long long get_file_size(const char *filepath);

// Computes a fast 64-bit hash of the first PARTIAL_HASH_SIZE bytes of filepath.
// Returns true on success and stores the digest in *out_hash.
bool compute_partial_hash(const char *filepath, uint64_t *out_hash);

// Computes a fast 64-bit hash of the entire contents of filepath using 64 KB reads.
// Returns true on success and stores the digest in *out_hash.
bool compute_full_hash(const char *filepath, uint64_t *out_hash);

// Compares two files byte-by-byte in 64 KB chunks.
// If known_size >= 0, skips redundant file-size queries.
// Returns true if contents are 100% identical, false otherwise.
bool are_files_identical_sized(const char *path1, const char *path2, long long known_size);

// Convenience wrapper that queries both file sizes before comparing.
bool are_files_identical(const char *path1, const char *path2);

#endif // COMPARATOR_H
