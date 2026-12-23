#ifndef RECOMP_WIN32_ARCHIVE_H
#define RECOMP_WIN32_ARCHIVE_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>

typedef struct Win32Archive Win32Archive;

// An immutable, read-only packaged archive with its own file position.
// `path` names the file for the read-ahead record (archive_warm.h).
Win32Archive *win32_archive_map(int fd, const char *path);
void win32_archive_retain(Win32Archive *archive);
void win32_archive_release(Win32Archive *archive);
ssize_t win32_archive_read(Win32Archive *archive, void *out, uint32_t count);
ssize_t win32_archive_pread(Win32Archive *archive, void *out, size_t count, int64_t offset);
int64_t win32_archive_seek(Win32Archive *archive, int64_t offset, int whence);

// A Win32 file handle owns one reference. Readers take a reference under the
// handle-table lock, so a concurrent CloseHandle cannot unmap their bytes.
uint32_t win32_handle_create_archive(int fd, Win32Archive *archive);
int win32_handle_file(uint32_t handle, Win32Archive **archive);

// The expansion file (OBB) holds the large read-only game files. Names are
// relative to the install folder and match without regard to case.
const char *win32_package_open(const char *path);
bool win32_package_stat(const char *name, struct stat *st);
const char *win32_package_name(unsigned index);            // NULL past the end
Win32Archive *win32_package_file(const char *name, int *fd);
int win32_handle_stat(uint32_t handle, struct stat *st);   // fstat for any file handle

#endif
