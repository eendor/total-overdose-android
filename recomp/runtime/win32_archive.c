#include "win32_archive.h"
#include "recomp_diag.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct Win32Archive {
    const uint8_t *bytes;    // NULL: read `source` at `base` instead.
    int source;
    int64_t base;
    size_t size;
    _Atomic int64_t position;
    atomic_uint refs;
};

Win32Archive *win32_archive_map(int fd, const char *path) {
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= 0 || (uint64_t)st.st_size > SIZE_MAX) return NULL;
    Win32Archive *archive = malloc(sizeof(*archive));
    if (!archive) return NULL;
    void *bytes = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (bytes == MAP_FAILED) { free(archive); return NULL; }
    archive->bytes = bytes;
    archive->size = (size_t)st.st_size;
    atomic_init(&archive->position, 0);
    atomic_init(&archive->refs, 1);
    (void)path;
    return archive;
}

void win32_archive_retain(Win32Archive *archive) {
    atomic_fetch_add_explicit(&archive->refs, 1, memory_order_relaxed);
}

void win32_archive_release(Win32Archive *archive) {
    if (archive && atomic_fetch_sub_explicit(&archive->refs, 1, memory_order_acq_rel) == 1) {
        if (archive->bytes) munmap((void *)archive->bytes, archive->size);
        free(archive);
    }
}

ssize_t win32_archive_read(Win32Archive *archive, void *out, uint32_t count) {
    int64_t pos = atomic_load_explicit(&archive->position, memory_order_relaxed);
    size_t bytes;
    do {
        if ((uint64_t)pos >= archive->size || !count) return 0;
        size_t left = archive->size - (size_t)pos;
        bytes = left < count ? left : count;
    } while (!atomic_compare_exchange_weak_explicit(&archive->position, &pos, pos + bytes,
                                                    memory_order_relaxed, memory_order_relaxed));
    // Pages not yet in memory are read from flash inside this copy.
    struct timespec from, to;
    clock_gettime(CLOCK_MONOTONIC, &from);
    if (archive->bytes) {
        memcpy(out, archive->bytes + pos, bytes);
    } else {
        for (size_t done = 0; done < bytes; ) {
            ssize_t got = pread(archive->source, (uint8_t *)out + done, bytes - done, (off_t)(archive->base + pos + (int64_t)done));
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) return -1;
            done += (size_t)got;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &to);
    recomp_diag_note(DIAG_WORK_DISK_NS, (uint64_t)((to.tv_sec - from.tv_sec) * 1000000000LL +
                                                   (to.tv_nsec - from.tv_nsec)));
    return (ssize_t)bytes;
}

ssize_t win32_archive_pread(Win32Archive *archive, void *out, size_t count, int64_t offset) {
    if (offset < 0 || (uint64_t)offset >= archive->size) return 0;
    size_t left = archive->size - (size_t)offset;
    if (count > left) count = left;
    if (!archive->bytes) return pread(archive->source, out, count, (off_t)(archive->base + offset));
    memcpy(out, archive->bytes + offset, count);
    return (ssize_t)count;
}

int64_t win32_archive_seek(Win32Archive *archive, int64_t offset, int whence) {
    int64_t old = atomic_load_explicit(&archive->position, memory_order_relaxed);
    int64_t next;
    do {
        int64_t base;
        switch (whence) {
            case SEEK_SET: base = 0; break;
            case SEEK_CUR: base = old; break;
            case SEEK_END: base = (int64_t)archive->size; break;
            default: return -1;
        }
        if (__builtin_add_overflow(base, offset, &next) || next < 0) return -1;
    } while (!atomic_compare_exchange_weak_explicit(&archive->position, &old, next,
                                                    memory_order_relaxed, memory_order_relaxed));
    return next;
}

// ---------------------------------------------------------------------------
// The package: an expansion file, or an APK with the game under assets/game/.
// Both are zips that store the game's files uncompressed, so each file is a plain
// byte range of the package. Anything else in an APK is skipped.
// ---------------------------------------------------------------------------
typedef struct { char *name; int64_t offset, size; } PackageEntry;
static PackageEntry *entries;
static unsigned entry_count;
static int package_fd = -1;
static struct stat package_stat;

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

static bool read_at(int fd, void *out, size_t size, int64_t offset) {
    for (size_t done = 0; done < size; ) {
        ssize_t got = pread(fd, (uint8_t *)out + done, size - done, (off_t)(offset + (int64_t)done));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        done += (size_t)got;
    }
    return true;
}

// Called once, before the guest starts. Returns NULL or what is wrong.
const char *win32_package_open(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return "cannot open the expansion file";
    const char *problem = "the expansion file is damaged";
    uint8_t end[22], *directory = NULL;
    PackageEntry *list = NULL;
    static const char inside[] = "assets/game/";
    const uint32_t skip = sizeof(inside) - 1;
    unsigned count = 0, filled = 0;
    size_t path_length = strlen(path);
    const bool apk = path_length > 4 && strcasecmp(path + path_length - 4, ".apk") == 0;
    // tools/make_package.py writes no archive comment, so the end record is last.
    if (fstat(fd, &st) != 0 || st.st_size < 22 || !read_at(fd, end, 22, st.st_size - 22) || le32(end) != 0x06054b50u) goto failed;
    count = le16(end + 10);
    uint32_t bytes = le32(end + 12), start = le32(end + 16);
    if (!count || (int64_t)start + bytes > st.st_size) goto failed;
    directory = malloc(bytes);
    list = calloc(count, sizeof(*list));
    if (!directory || !list || !read_at(fd, directory, bytes, start)) goto failed;
    uint32_t at = 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t *e = directory + at;
        if (bytes - at < 46 || le32(e) != 0x02014b50u) goto failed;
        uint32_t name = le16(e + 28), size = le32(e + 24), header = le32(e + 42);
        uint32_t length = 46 + name + le16(e + 30) + le16(e + 32);
        uint8_t local[30];
        if (bytes - at < length) goto failed;
        const char *text = (const char *)e + 46;
        if (apk) {
            if (name <= skip || memcmp(text, inside, skip) != 0) { at += length; continue; }
            text += skip;
            name -= skip;
        }
        if (le16(e + 10) != 0 || le32(e + 20) != size ||
            !read_at(fd, local, 30, header) || le32(local) != 0x04034b50u) goto failed;
        list[filled].offset = (int64_t)header + 30 + le16(local + 26) + le16(local + 28);
        list[filled].size = size;
        if (list[filled].offset + size > start) goto failed;
        list[filled].name = strndup(text, name);
        if (!list[filled].name) goto failed;
        ++filled;
        at += length;
    }
    if (!filled) goto failed;
    free(directory);
    entries = list;
    entry_count = filled;
    package_fd = fd;
    package_stat = st;
    return NULL;
failed:
    for (unsigned i = 0; i < filled; ++i) free(list[i].name);
    free(list);
    free(directory);
    close(fd);
    return problem;
}

static const PackageEntry *find_entry(const char *name) {
    while (*name == '/') ++name;
    for (unsigned i = 0; i < entry_count; ++i)
        if (strcasecmp(entries[i].name, name) == 0) return &entries[i];
    return NULL;
}

static void entry_stat(int64_t size, struct stat *st) {
    *st = package_stat;
    st->st_mode = S_IFREG | 0444;
    st->st_size = (off_t)size;
}

bool win32_package_stat(const char *name, struct stat *st) {
    const PackageEntry *e = find_entry(name);
    if (e) entry_stat(e->size, st);
    return e != NULL;
}

const char *win32_package_name(unsigned index) { return index < entry_count ? entries[index].name : NULL; }

Win32Archive *win32_package_file(const char *name, int *fd) {
    const PackageEntry *e = find_entry(name);
    Win32Archive *archive = e ? malloc(sizeof(*archive)) : NULL;
    if (!archive) return NULL;
    *fd = dup(package_fd);           // Owned by the handle, like any other file.
    if (*fd < 0) { free(archive); return NULL; }
    archive->bytes = NULL;
    archive->source = package_fd;
    archive->base = e->offset;
    archive->size = (size_t)e->size;
    atomic_init(&archive->position, 0);
    atomic_init(&archive->refs, 1);
    return archive;
}

int win32_handle_stat(uint32_t handle, struct stat *st) {
    Win32Archive *archive;
    int fd = win32_handle_file(handle, &archive);
    int result = fd < 0 ? -1 : fstat(fd, st);
    if (archive) {
        if (result == 0 && !archive->bytes) entry_stat((int64_t)archive->size, st);
        win32_archive_release(archive);
    }
    return result;
}
