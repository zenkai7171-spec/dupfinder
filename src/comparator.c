#include "comparator.h"
#include "scanner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

// ---- Zero-dependency streaming XXH64 hash (seed = 0) ----

#define XXH_PRIME64_1 0x9E3779B185EBCA87ULL
#define XXH_PRIME64_2 0xC2B2AE3D27D4EB4FULL
#define XXH_PRIME64_3 0x165667B19E3779F9ULL
#define XXH_PRIME64_4 0x85EBCA77C2B2AE63ULL
#define XXH_PRIME64_5 0x27D4EB2F165667C5ULL

typedef struct {
    uint64_t total_len;
    uint64_t v1;
    uint64_t v2;
    uint64_t v3;
    uint64_t v4;
    unsigned char mem[32];
    size_t memsize;
} Xxh64State;

static uint64_t xxh_rotl64(uint64_t x, unsigned int r) {
    return (x << r) | (x >> (64U - r));
}

static uint64_t xxh_read64_le(const unsigned char *p) {
    return ((uint64_t)p[0])       |
           ((uint64_t)p[1] << 8)  |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) |
           ((uint64_t)p[7] << 56);
}

static uint32_t xxh_read32_le(const unsigned char *p) {
    return ((uint32_t)p[0])       |
           ((uint32_t)p[1] << 8)  |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t xxh64_round(uint64_t acc, uint64_t input) {
    acc += input * XXH_PRIME64_2;
    acc = xxh_rotl64(acc, 31);
    acc *= XXH_PRIME64_1;
    return acc;
}

static uint64_t xxh64_merge_round(uint64_t acc, uint64_t val) {
    val = xxh64_round(0, val);
    acc ^= val;
    acc = acc * XXH_PRIME64_1 + XXH_PRIME64_4;
    return acc;
}

static void xxh64_init(Xxh64State *s) {
    memset(s, 0, sizeof(*s));
    s->v1 = XXH_PRIME64_1 + XXH_PRIME64_2;
    s->v2 = XXH_PRIME64_2;
    s->v3 = 0;
    s->v4 = (uint64_t)0 - XXH_PRIME64_1;
}

static void xxh64_update(Xxh64State *s, const unsigned char *data, size_t len) {
    if (len == 0) {
        return;
    }

    s->total_len += (uint64_t)len;
    const unsigned char *p = data;
    const unsigned char *end = data + len;

    if (s->memsize + len < 32) {
        memcpy(s->mem + s->memsize, p, len);
        s->memsize += len;
        return;
    }

    if (s->memsize > 0) {
        size_t fill = 32 - s->memsize;
        memcpy(s->mem + s->memsize, p, fill);
        s->v1 = xxh64_round(s->v1, xxh_read64_le(s->mem));
        s->v2 = xxh64_round(s->v2, xxh_read64_le(s->mem + 8));
        s->v3 = xxh64_round(s->v3, xxh_read64_le(s->mem + 16));
        s->v4 = xxh64_round(s->v4, xxh_read64_le(s->mem + 24));
        p += fill;
        s->memsize = 0;
    }

    while ((size_t)(end - p) >= 32) {
        s->v1 = xxh64_round(s->v1, xxh_read64_le(p));
        s->v2 = xxh64_round(s->v2, xxh_read64_le(p + 8));
        s->v3 = xxh64_round(s->v3, xxh_read64_le(p + 16));
        s->v4 = xxh64_round(s->v4, xxh_read64_le(p + 24));
        p += 32;
    }

    if (p < end) {
        size_t rem = (size_t)(end - p);
        memcpy(s->mem, p, rem);
        s->memsize = rem;
    }
}

static uint64_t xxh64_digest(const Xxh64State *s) {
    uint64_t h;
    if (s->total_len >= 32) {
        h = xxh_rotl64(s->v1, 1) +
            xxh_rotl64(s->v2, 7) +
            xxh_rotl64(s->v3, 12) +
            xxh_rotl64(s->v4, 18);
        h = xxh64_merge_round(h, s->v1);
        h = xxh64_merge_round(h, s->v2);
        h = xxh64_merge_round(h, s->v3);
        h = xxh64_merge_round(h, s->v4);
    } else {
        h = XXH_PRIME64_5;
    }

    h += s->total_len;

    const unsigned char *p = s->mem;
    const unsigned char *end = s->mem + s->memsize;

    while ((size_t)(end - p) >= 8) {
        uint64_t k1 = xxh64_round(0, xxh_read64_le(p));
        h ^= k1;
        h = xxh_rotl64(h, 27) * XXH_PRIME64_1 + XXH_PRIME64_4;
        p += 8;
    }

    if ((size_t)(end - p) >= 4) {
        h ^= (uint64_t)xxh_read32_le(p) * XXH_PRIME64_1;
        h = xxh_rotl64(h, 23) * XXH_PRIME64_2 + XXH_PRIME64_3;
        p += 4;
    }

    while (p < end) {
        h ^= (uint64_t)(*p) * XXH_PRIME64_5;
        h = xxh_rotl64(h, 11) * XXH_PRIME64_1;
        p++;
    }

    h ^= h >> 33;
    h *= XXH_PRIME64_2;
    h ^= h >> 29;
    h *= XXH_PRIME64_3;
    h ^= h >> 32;
    return h;
}

// ---- Platform sequential file handle wrapper ----

#ifdef _WIN32

typedef HANDLE DfFile;
#define DF_INVALID_FILE INVALID_HANDLE_VALUE

static DfFile df_open_read(const char *path) {
    wchar_t *wpath = utf8_to_win_long_path(path);
    if (!wpath) {
        return DF_INVALID_FILE;
    }
    HANDLE h = CreateFileW(wpath,
                           GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL,
                           OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN,
                           NULL);
    free(wpath);
    return h;
}

static void df_close(DfFile f) {
    if (f != DF_INVALID_FILE) {
        CloseHandle(f);
    }
}

static bool df_read_chunk(DfFile f, unsigned char *buf, size_t max_bytes, size_t *out_bytes) {
    size_t total = 0;
    while (total < max_bytes) {
        DWORD to_read = (DWORD)(max_bytes - total);
        DWORD got = 0;
        if (!ReadFile(f, buf + total, to_read, &got, NULL)) {
            return false;
        }
        if (got == 0) {
            break; // EOF
        }
        total += (size_t)got;
    }
    *out_bytes = total;
    return true;
}

long long get_file_size(const char *filepath) {
    if (!filepath) {
        return -1;
    }
    wchar_t *wpath = utf8_to_win_long_path(filepath);
    if (!wpath) {
        return -1;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad;
    BOOL ok = GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad);
    free(wpath);
    if (!ok) {
        return -1;
    }
    uint64_t size = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    return (long long)size;
}

#else // POSIX / stdio

typedef FILE *DfFile;
#define DF_INVALID_FILE NULL

static DfFile df_open_read(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f) {
        // Avoid redundant stdio buffering when reading directly into 64 KB buffers.
        (void)setvbuf(f, NULL, _IONBF, 0);
    }
    return f;
}

static void df_close(DfFile f) {
    if (f != DF_INVALID_FILE) {
        fclose(f);
    }
}

static bool df_read_chunk(DfFile f, unsigned char *buf, size_t max_bytes, size_t *out_bytes) {
    size_t total = 0;
    while (total < max_bytes) {
        size_t got = fread(buf + total, 1, max_bytes - total, f);
        total += got;
        if (got == 0) {
            if (ferror(f)) {
                return false;
            }
            break; // EOF
        }
    }
    *out_bytes = total;
    return true;
}

long long get_file_size(const char *filepath) {
    if (!filepath) {
        return -1;
    }
    struct stat st;
    if (stat(filepath, &st) == 0) {
        return (long long)st.st_size;
    }
    return -1;
}

#endif // _WIN32

// ---- Public comparator & hashing functions ----

bool compute_partial_hash(const char *filepath, uint64_t *out_hash) {
    if (!filepath || !out_hash) {
        return false;
    }

    DfFile f = df_open_read(filepath);
    if (f == DF_INVALID_FILE) {
        return false;
    }

    unsigned char buf[PARTIAL_HASH_SIZE];
    size_t bytes = 0;
    bool ok = df_read_chunk(f, buf, sizeof(buf), &bytes);
    df_close(f);

    if (!ok) {
        return false;
    }

    Xxh64State state;
    xxh64_init(&state);
    xxh64_update(&state, buf, bytes);
    *out_hash = xxh64_digest(&state);
    return true;
}

bool compute_full_hash(const char *filepath, uint64_t *out_hash) {
    if (!filepath || !out_hash) {
        return false;
    }

    DfFile f = df_open_read(filepath);
    if (f == DF_INVALID_FILE) {
        return false;
    }

    unsigned char *buf = malloc(IO_CHUNK_SIZE);
    if (!buf) {
        df_close(f);
        return false;
    }

    Xxh64State state;
    xxh64_init(&state);

    bool ok = true;
    while (1) {
        size_t bytes = 0;
        if (!df_read_chunk(f, buf, IO_CHUNK_SIZE, &bytes)) {
            ok = false;
            break;
        }
        if (bytes == 0) {
            break;
        }
        xxh64_update(&state, buf, bytes);
    }

    free(buf);
    df_close(f);

    if (!ok) {
        return false;
    }

    *out_hash = xxh64_digest(&state);
    return true;
}

bool are_files_identical_sized(const char *path1, const char *path2, long long known_size) {
    if (!path1 || !path2) {
        return false;
    }

    if (known_size < 0) {
        long long size1 = get_file_size(path1);
        long long size2 = get_file_size(path2);
        if (size1 < 0 || size2 < 0 || size1 != size2) {
            return false;
        }
    }

    DfFile f1 = df_open_read(path1);
    DfFile f2 = df_open_read(path2);
    if (f1 == DF_INVALID_FILE || f2 == DF_INVALID_FILE) {
        df_close(f1);
        df_close(f2);
        return false;
    }

    unsigned char *buf1 = malloc(IO_CHUNK_SIZE);
    unsigned char *buf2 = malloc(IO_CHUNK_SIZE);
    if (!buf1 || !buf2) {
        free(buf1);
        free(buf2);
        df_close(f1);
        df_close(f2);
        return false;
    }

    bool identical = true;
    while (1) {
        size_t bytes1 = 0;
        size_t bytes2 = 0;
        if (!df_read_chunk(f1, buf1, IO_CHUNK_SIZE, &bytes1) ||
            !df_read_chunk(f2, buf2, IO_CHUNK_SIZE, &bytes2)) {
            identical = false;
            break;
        }

        if (bytes1 != bytes2) {
            identical = false;
            break;
        }

        if (bytes1 == 0) {
            break;
        }

        if (memcmp(buf1, buf2, bytes1) != 0) {
            identical = false;
            break;
        }
    }

    free(buf1);
    free(buf2);
    df_close(f1);
    df_close(f2);
    return identical;
}

bool are_files_identical(const char *path1, const char *path2) {
    return are_files_identical_sized(path1, path2, -1);
}
