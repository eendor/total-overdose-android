// Win32 imports used by TOD.exe, DieselPowerImplementation.dll and binkw32.dll
// that the shared runtime does not cover elsewhere.
//
// Where Android has no equivalent (GDI drawing, WinMM output, other processes)
// the call reports the documented Win32 failure, so the caller takes the
// branch it was written to take on a PC without that facility.
#define _GNU_SOURCE
#include "recomp_runtime.h"
#include "win32_abi.h"
#include "win32_archive.h"
#include "gles_platform.h"
#include "recomp_profile.h"

#include <android/log.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

int      win32_translate_path(const char *guest, char *out, size_t out_size);
uint32_t win32_handle_create_file(int fd);
int      win32_handle_fd(uint32_t handle);
uint32_t win32_nls_case(uint32_t cp, int upper);
uint16_t win32_nls_mask(uint16_t unit, unsigned column);
bool     win32_window_active(void);

#define LOGI(...) recomp_android_log(ANDROID_LOG_INFO, "recomp", __VA_ARGS__)
#define LOGW(...) recomp_android_log(ANDROID_LOG_WARN, "recomp", __VA_ARGS__)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static uint32_t put_string(uint32_t out, uint32_t capacity, const char *text) {
    uint32_t length = (uint32_t)strlen(text);
    if (!out || capacity <= length) return length + 1;
    memcpy(recomp_ptr(out), text, length + 1);
    return length;
}

// ---------------------------------------------------------------------------
// KERNEL32: version, memory, startup
// ---------------------------------------------------------------------------
// Windows XP SP2, the newest system the game was released for.
WIN32_IMPORT(kernel32, GetVersion) { return_stdcall(cpu, 0x0A280105u, 0); }

WIN32_IMPORT(kernel32, GetVersionExA) {
    uint32_t info = ARG32(0), size = info ? recomp_read32(info) : 0;
    if (size != 148 && size != 156) {
        win32_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return_stdcall(cpu, 0, 1);
        return;
    }
    memset((uint8_t *)recomp_ptr(info) + 4, 0, size - 4);
    recomp_write32(info + 4, 5);
    recomp_write32(info + 8, 1);
    recomp_write32(info + 12, 2600);
    recomp_write32(info + 16, 2);          // VER_PLATFORM_WIN32_NT
    memcpy(recomp_ptr(info + 20), "Service Pack 2", 15);
    if (size == 156) {
        recomp_write16(info + 148, 2);     // wServicePackMajor
        recomp_write16(info + 152, 0x100); // VER_SUITE_SINGLEUSERTS
        recomp_write8(info + 154, 1);      // VER_NT_WORKSTATION
    }
    return_stdcall(cpu, 1, 1);
}

// The guest address space holds about 1 GiB of heap; report that, not the
// phone's total, so no 32-bit size calculation in the game can overflow.
#define REPORTED_MEMORY 0x40000000u

WIN32_IMPORT(kernel32, GlobalMemoryStatus) {
    uint32_t values[] = { 32, 25, REPORTED_MEMORY, REPORTED_MEMORY / 4 * 3, REPORTED_MEMORY * 2,
                          REPORTED_MEMORY, 0x7ffe0000u, 0x60000000u };
    memcpy(recomp_ptr(ARG32(0)), values, sizeof(values));
    return_stdcall_void(cpu, 1);
}

WIN32_IMPORT(kernel32, GlobalMemoryStatusEx) {
    uint32_t out = ARG32(0);
    if (!out || recomp_read32(out) != 64) {
        win32_set_last_error(ERROR_INVALID_PARAMETER);
        return_stdcall(cpu, 0, 1);
        return;
    }
    uint64_t values[] = { REPORTED_MEMORY, REPORTED_MEMORY / 4 * 3, 2ull * REPORTED_MEMORY,
                          REPORTED_MEMORY, 0x7ffe0000u, 0x60000000u, 0 };
    recomp_write32(out + 4, 25);
    memcpy(recomp_ptr(out + 8), values, sizeof(values));
    return_stdcall(cpu, 1, 1);
}

WIN32_IMPORT(kernel32, GetStartupInfoA) {
    uint32_t info = ARG32(0);
    memset(recomp_ptr(info), 0, 68);
    recomp_write32(info, 68);
    return_stdcall_void(cpu, 1);
}

WIN32_IMPORT(kernel32, SetHandleCount) { return_stdcall(cpu, ARG32(0), 1); }

// All guest heaps share one allocator, as the process heap does. Each module's
// CRT creates one heap at start-up and destroys it only at process exit.
WIN32_IMPORT(kernel32, HeapCreate)  { return_stdcall(cpu, 0x00BEEF01u, 3); }
WIN32_IMPORT(kernel32, HeapDestroy) { return_stdcall(cpu, 1, 1); }

WIN32_IMPORT(kernel32, GetWindowsDirectoryA) {
    return_stdcall(cpu, put_string(ARG32(0), ARG32(1), "C:\\Windows"), 2);
}
WIN32_IMPORT(kernel32, GetSystemDirectoryA) {
    return_stdcall(cpu, put_string(ARG32(0), ARG32(1), "C:\\Windows\\System32"), 2);
}

// (flags, source, id, language, buffer, size, args): no message tables here.
WIN32_IMPORT(kernel32, FormatMessageA) {
    win32_set_last_error(317);  // ERROR_MR_MID_NOT_FOUND
    return_stdcall(cpu, 0, 7);
}

// ---------------------------------------------------------------------------
// KERNEL32: environment (the wide versions own the storage)
// ---------------------------------------------------------------------------
void imp_kernel32__SetEnvironmentVariableW(Cpu *cpu);
void imp_kernel32__GetEnvironmentStringsW(Cpu *cpu);

static uint32_t widen(uint32_t text) {
    if (!text) return 0;
    uint32_t length = (uint32_t)strlen((const char *)recomp_ptr(text));
    uint32_t out = guest_alloc(2 * (length + 1));
    for (uint32_t i = 0; out && i <= length; ++i) recomp_write16(out + 2 * i, recomp_read8(text + i));
    return out;
}

WIN32_IMPORT(kernel32, SetEnvironmentVariableA) {
    uint32_t name = widen(ARG32(0)), value = widen(ARG32(1));
    if ((ARG32(0) && !name) || (ARG32(1) && !value)) {
        if (name) guest_free(name);
        if (value) guest_free(value);
        win32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return_stdcall(cpu, 0, 2);
        return;
    }
    recomp_write32(cpu->esp + 4, name);
    recomp_write32(cpu->esp + 8, value);
    imp_kernel32__SetEnvironmentVariableW(cpu);
    if (name) guest_free(name);
    if (value) guest_free(value);
}

WIN32_IMPORT(kernel32, GetEnvironmentStrings) {
    imp_kernel32__GetEnvironmentStringsW(cpu);
    uint32_t block = cpu->eax;
    if (!block) return;
    // Narrow in place: the output never overtakes the input.
    for (uint32_t i = 0;; ++i) {
        uint16_t unit = recomp_read16(block + 2 * i), next = recomp_read16(block + 2 * i + 2);
        recomp_write8(block + i, unit < 256 ? (uint8_t)unit : '?');
        if (!unit && !next) { recomp_write8(block + i + 1, 0); break; }
    }
}
WIN32_IMPORT(kernel32, FreeEnvironmentStringsA) {
    guest_free(ARG32(0));
    return_stdcall(cpu, 1, 1);
}

// ---------------------------------------------------------------------------
// KERNEL32: files
// ---------------------------------------------------------------------------
WIN32_IMPORT(kernel32, GetDiskFreeSpaceExA) {
    char path[1024];
    struct statvfs fs;
    const char *guest = ARG32(0) ? guest_ptr(ARG32(0)) : ".";
    if (!win32_translate_path(guest, path, sizeof(path)) || statvfs(path, &fs) != 0) {
        win32_set_last_error(ERROR_PATH_NOT_FOUND);
        return_stdcall(cpu, 0, 4);
        return;
    }
    uint64_t values[] = { (uint64_t)fs.f_bavail * fs.f_frsize, (uint64_t)fs.f_blocks * fs.f_frsize,
                          (uint64_t)fs.f_bfree * fs.f_frsize };
    for (unsigned i = 0; i < 3; ++i)
        if (ARG32(1 + i)) memcpy(recomp_ptr(ARG32(1 + i)), &values[i], 8);
    return_stdcall(cpu, 1, 4);
}

WIN32_IMPORT(kernel32, RemoveDirectoryA) {
    char path[1024];
    bool ok = win32_translate_path(guest_ptr(ARG32(0)), path, sizeof(path)) && rmdir(path) == 0;
    if (!ok) win32_set_last_error(errno == ENOENT ? ERROR_PATH_NOT_FOUND : 145u); // ERROR_DIR_NOT_EMPTY
    return_stdcall(cpu, ok, 1);
}

// Read-only file views are copied into guest memory. Writable or page-file
// backed sections are refused rather than silently losing their writes.
WIN32_IMPORT(kernel32, CreateFileMappingA) {
    int fd = win32_handle_fd(ARG32(0));
    uint32_t protect = ARG32(2) & 0xffu;
    if (fd < 0 || (protect != 2u && protect != 8u)) {   // PAGE_READONLY, PAGE_WRITECOPY
        LOGW("CreateFileMapping refused: handle %#x protect %#x", ARG32(0), ARG32(2));
        win32_set_last_error(fd < 0 ? ERROR_INVALID_HANDLE : ERROR_ACCESS_DENIED);
        return_stdcall(cpu, 0, 6);
        return;
    }
    Win32Archive *archive;
    win32_handle_file(ARG32(0), &archive);      // The section keeps its own reference.
    int copy = dup(fd);
    uint32_t handle = copy < 0 ? UINT32_MAX : win32_handle_create_archive(copy, archive);
    if (handle == UINT32_MAX) {
        win32_archive_release(archive);
        if (copy >= 0) close(copy);
        win32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        handle = 0;
    } else win32_set_last_error(ERROR_SUCCESS);
    return_stdcall(cpu, handle, 6);
}

WIN32_IMPORT(kernel32, MapViewOfFile) {
    Win32Archive *archive;
    int fd = win32_handle_file(ARG32(0), &archive);
    uint64_t offset = (uint64_t)ARG32(2) << 32 | ARG32(3), size = ARG32(4);
    struct stat st;
    if (win32_handle_stat(ARG32(0), &st) != 0 || offset > (uint64_t)st.st_size) {
        win32_archive_release(archive);
        win32_set_last_error(ERROR_INVALID_HANDLE);
        return_stdcall(cpu, 0, 5);
        return;
    }
    if (!size) size = (uint64_t)st.st_size - offset;
    uint32_t view = size && size < 0x40000000u ? guest_alloc_zeroed((uint32_t)size) : 0;
    uint64_t done = 0;
    while (view && done < size) {
        void *to = (uint8_t *)recomp_ptr(view) + done;
        ssize_t got = archive ? win32_archive_pread(archive, to, size - done, (int64_t)(offset + done))
                              : pread(fd, to, size - done, (off_t)(offset + done));
        if (got <= 0) break;
        done += (uint64_t)got;
    }
    win32_archive_release(archive);
    if (!view) win32_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return_stdcall(cpu, view, 5);
}
WIN32_IMPORT(kernel32, UnmapViewOfFile) { return_stdcall(cpu, (uint32_t)guest_free(ARG32(0)), 1); }

// ---------------------------------------------------------------------------
// KERNEL32: probes, resources, other processes
// ---------------------------------------------------------------------------
static bool bad_pointer(uint32_t address, uint32_t size) {
    return size && (address < 0x10000u || address + size < address);
}
WIN32_IMPORT(kernel32, IsBadCodePtr)  { return_stdcall(cpu, bad_pointer(ARG32(0), 1), 1); }
WIN32_IMPORT(kernel32, IsBadReadPtr)  { return_stdcall(cpu, bad_pointer(ARG32(0), ARG32(1)), 2); }
WIN32_IMPORT(kernel32, IsBadWritePtr) { return_stdcall(cpu, bad_pointer(ARG32(0), ARG32(1)), 2); }

WIN32_IMPORT(kernel32, FindResourceExA) {
    win32_set_last_error(1814);  // ERROR_RESOURCE_NAME_NOT_FOUND
    return_stdcall(cpu, 0, 4);
}
WIN32_IMPORT(kernel32, LoadResource) {
    win32_set_last_error(ERROR_INVALID_HANDLE);
    return_stdcall(cpu, 0, 2);
}
WIN32_IMPORT(kernel32, LockResource) { return_stdcall(cpu, 0, 1); }

WIN32_IMPORT(kernel32, OpenProcess) {
    win32_set_last_error(ERROR_ACCESS_DENIED);
    return_stdcall(cpu, 0, 3);
}
WIN32_IMPORT(kernel32, OpenEventA) {
    win32_set_last_error(ERROR_FILE_NOT_FOUND);
    return_stdcall(cpu, 0, 3);
}

// An Android app cannot list other processes. WinMain exits if enumeration
// itself fails, so report success with an empty list.
WIN32_IMPORT(psapi, EnumProcesses) {
    if (ARG32(2)) recomp_write32(ARG32(2), 0);
    return_stdcall(cpu, 1, 3);
}
WIN32_IMPORT(psapi, EnumProcessModules) {
    if (ARG32(3)) recomp_write32(ARG32(3), 0);
    win32_set_last_error(ERROR_INVALID_HANDLE);
    return_stdcall(cpu, 0, 4);
}
WIN32_IMPORT(psapi, GetModuleBaseNameA) {
    win32_set_last_error(ERROR_INVALID_HANDLE);
    return_stdcall(cpu, 0, 4);
}

WIN32_IMPORT(kernel32, InterlockedExchange) {
    return_stdcall(cpu, recomp_atomic_rmw(ARG32(0), 4, RECOMP_ATOMIC_EXCHANGE, ARG32(1), 0), 2);
}
WIN32_IMPORT(kernel32, InterlockedIncrement) {
    return_stdcall(cpu, recomp_atomic_rmw(ARG32(0), 4, RECOMP_ATOMIC_ADD, 1, 0) + 1, 1);
}
WIN32_IMPORT(kernel32, InterlockedDecrement) {
    return_stdcall(cpu, recomp_atomic_rmw(ARG32(0), 4, RECOMP_ATOMIC_SUB, 1, 0) - 1, 1);
}

// ---------------------------------------------------------------------------
// KERNEL32: ANSI text (code page 1252)
// ---------------------------------------------------------------------------
static uint32_t from_1252(uint8_t c) {
    static const uint16_t high[32] = {
        0x20ac, 0x81, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030, 0x160, 0x2039, 0x152,
        0x8d, 0x17d, 0x8f, 0x90, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x2dc, 0x2122,
        0x161, 0x203a, 0x153, 0x9d, 0x17e, 0x178 };
    return c >= 0x80 && c < 0xa0 ? high[c - 0x80] : c;
}
static uint8_t to_1252(uint32_t cp, uint8_t fallback) {
    if (cp < 0x80 || (cp >= 0xa0 && cp < 0x100)) return (uint8_t)cp;
    for (unsigned c = 0x80; c < 0xa0; ++c) if (from_1252((uint8_t)c) == cp) return (uint8_t)c;
    return fallback;
}
static int32_t text_length(uint32_t text, int32_t length) {
    return length < 0 ? (int32_t)strlen((const char *)recomp_ptr(text)) + 1 : length;
}

// (locale, type, source, count, out)
WIN32_IMPORT(kernel32, GetStringTypeA) {
    uint32_t type = ARG32(1), src = ARG32(2), out = ARG32(4);
    if (!src || !out || (type != 1 && type != 2 && type != 4)) {
        win32_set_last_error(ERROR_INVALID_PARAMETER);
        return_stdcall(cpu, 0, 5);
        return;
    }
    int32_t n = text_length(src, (int32_t)ARG32(3));
    for (int32_t i = 0; i < n; ++i)
        recomp_write16(out + 2u * (uint32_t)i,
                       win32_nls_mask((uint16_t)from_1252(recomp_read8(src + (uint32_t)i)), type == 4 ? 2 : type - 1));
    return_stdcall(cpu, 1, 5);
}

// (locale, flags, source, count, out, capacity)
WIN32_IMPORT(kernel32, LCMapStringA) {
    uint32_t flags = ARG32(1), src = ARG32(2), out = ARG32(4);
    int32_t capacity = (int32_t)ARG32(5);
    bool lower = flags & 0x100, upper = flags & 0x200;
    if (!src || lower == upper || (flags & 0x400) || capacity < 0) {
        win32_set_last_error(ERROR_INVALID_PARAMETER);
        return_stdcall(cpu, 0, 6);
        return;
    }
    int32_t n = text_length(src, (int32_t)ARG32(3));
    if (capacity && capacity < n) {
        win32_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return_stdcall(cpu, 0, 6);
        return;
    }
    for (int32_t i = 0; capacity && i < n; ++i) {
        uint8_t c = recomp_read8(src + (uint32_t)i);
        recomp_write8(out + (uint32_t)i, to_1252(win32_nls_case(from_1252(c), upper), c));
    }
    return_stdcall(cpu, (uint32_t)n, 6);
}

// (locale, flags, a, count, b, count)
WIN32_IMPORT(kernel32, CompareStringA) {
    uint32_t flags = ARG32(1), a = ARG32(2), b = ARG32(4);
    int32_t na = (int32_t)ARG32(3), nb = (int32_t)ARG32(5);
    if (!a || !b) {
        win32_set_last_error(ERROR_INVALID_PARAMETER);
        return_stdcall(cpu, 0, 6);
        return;
    }
    if (na < 0) na = text_length(a, na) - 1;
    if (nb < 0) nb = text_length(b, nb) - 1;
    int tie = 0;
    for (int32_t i = 0; i < na || i < nb; ++i) {
        uint32_t ca = i < na ? from_1252(recomp_read8(a + (uint32_t)i)) : 0;
        uint32_t cb = i < nb ? from_1252(recomp_read8(b + (uint32_t)i)) : 0;
        uint32_t la = win32_nls_case(ca, 0), lb = win32_nls_case(cb, 0);
        if (la != lb) { return_stdcall(cpu, la < lb ? 1 : 3, 6); return; }
        if (!tie && ca != cb && !(flags & 1)) tie = ca > cb ? -1 : 1;   // lower case sorts first
    }
    return_stdcall(cpu, (uint32_t)(2 + tie), 6);
}

WIN32_IMPORT(kernel32, EnumSystemLocalesA) {
    uint32_t callback = ARG32(0), text = guest_alloc(9);
    if (!callback || !text) { return_stdcall(cpu, 0, 2); return; }
    memcpy(recomp_ptr(text), "00000409", 9);
    recomp_call_guest(cpu, callback, 1, &text);
    guest_free(text);
    return_stdcall(cpu, 1, 2);
}

// ---------------------------------------------------------------------------
// USER32: the parts of a desktop window that do not exist here
// ---------------------------------------------------------------------------
WIN32_IMPORT(user32, SetCapture)      { return_stdcall(cpu, 0, 1); }
WIN32_IMPORT(user32, ReleaseCapture)  { return_stdcall(cpu, 1, 0); }
WIN32_IMPORT(user32, GetClassLongA)   { return_stdcall(cpu, 0, 2); }
WIN32_IMPORT(user32, GetMenu)         { return_stdcall(cpu, 0, 1); }
WIN32_IMPORT(user32, SetMenu)         { return_stdcall(cpu, 1, 2); }
WIN32_IMPORT(user32, SetWindowTextA)  { return_stdcall(cpu, 1, 2); }
WIN32_IMPORT(user32, SetCursor)       { return_stdcall(cpu, 0, 1); }
WIN32_IMPORT(user32, IsWindowVisible) { return_stdcall(cpu, 1, 1); }
WIN32_IMPORT(user32, IsIconic)        { return_stdcall(cpu, !win32_window_active(), 1); }
WIN32_IMPORT(user32, UnregisterClassA) { return_stdcall(cpu, 1, 2); }
WIN32_IMPORT(user32, GetTopWindow)    { return_stdcall(cpu, 0, 1); }
WIN32_IMPORT(user32, ChangeDisplaySettingsA) { return_stdcall(cpu, 0, 2); }  // DISP_CHANGE_SUCCESSFUL
WIN32_IMPORT(user32, GetWindowThreadProcessId) {
    if (ARG32(1)) recomp_write32(ARG32(1), (uint32_t)getpid());
    return_stdcall(cpu, (uint32_t)getpid(), 2);   // the window belongs to the main guest thread
}
// The main loop (sub_43bc30) stops the game and its sound while showCmd is
// SW_SHOWMINIMIZED, which is how it pauses when the app is in the background.
WIN32_IMPORT(user32, GetWindowPlacement) {
    uint32_t out = ARG32(1), width, height;
    gles_display_size(&width, &height);
    uint32_t values[11] = { 44, 0, win32_window_active() ? 1 : 2, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, 0, 0, width, height };
    memcpy(recomp_ptr(out), values, sizeof(values));
    return_stdcall(cpu, 1, 2);
}
WIN32_IMPORT(user32, BeginPaint) {
    memset(recomp_ptr(ARG32(1)), 0, 64);
    recomp_write32(ARG32(1), 0x00050001u);
    return_stdcall(cpu, 0x00050001u, 2);
}
WIN32_IMPORT(user32, EndPaint) { return_stdcall(cpu, 1, 2); }
WIN32_IMPORT(user32, MessageBoxW) {
    char text[2][512];
    for (unsigned t = 0; t < 2; ++t) {
        uint32_t in = ARG32(1 + t), i = 0;
        for (uint16_t c; in && i + 1 < sizeof(text[t]) && (c = recomp_read16(in + 2 * i)); ++i)
            text[t][i] = c < 256 ? (char)c : '?';
        text[t][i] = 0;
    }
    LOGW("guest MessageBox: [%s] %s", text[1], text[0]);
    return_stdcall(cpu, 1, 4);
}

// ---------------------------------------------------------------------------
// GDI32: Bink's software blitters. The game copies video frames into D3D
// textures instead, so report that GDI surfaces cannot be created.
// ---------------------------------------------------------------------------
WIN32_IMPORT(gdi32, GetDeviceCaps) {
    uint32_t width, height, value = 0;
    gles_display_size(&width, &height);
    switch (ARG32(1)) {
        case 8:  value = width;  break;   // HORZRES
        case 10: value = height; break;   // VERTRES
        case 12: value = 32; break;       // BITSPIXEL
        case 14: value = 1;  break;       // PLANES
        case 88: case 90: value = 96; break;
    }
    return_stdcall(cpu, value, 2);
}
#define GDI_FAIL(name, argc, value) \
    WIN32_IMPORT(gdi32, name) { \
        static atomic_bool seen; \
        if (!atomic_exchange(&seen, true)) LOGW("GDI32!" #name " is not available"); \
        return_stdcall(cpu, value, argc); \
    }
GDI_FAIL(CreateCompatibleDC, 1, 0)
GDI_FAIL(CreateCompatibleBitmap, 3, 0)
GDI_FAIL(CreateDIBSection, 6, 0)
GDI_FAIL(DeleteDC, 1, 0)
GDI_FAIL(GetDIBits, 7, 0)
GDI_FAIL(GetPixel, 3, UINT32_MAX)
GDI_FAIL(SelectObject, 2, 0)
GDI_FAIL(SetPixel, 4, UINT32_MAX)
GDI_FAIL(SetStretchBltMode, 2, 0)
GDI_FAIL(StretchBlt, 11, 0)

// ---------------------------------------------------------------------------
// WINMM waveOut: sound goes through DirectSound; there is no wave device.
// ---------------------------------------------------------------------------
#define WAVE_FAIL(name, argc, error) WIN32_IMPORT(winmm, name) { return_stdcall(cpu, error, argc); }
WAVE_FAIL(waveOutOpen, 6, 6)               // MMSYSERR_NODRIVER
WAVE_FAIL(waveOutClose, 1, 5)              // MMSYSERR_INVALHANDLE
WAVE_FAIL(waveOutPause, 1, 5)
WAVE_FAIL(waveOutPrepareHeader, 3, 5)
WAVE_FAIL(waveOutReset, 1, 5)
WAVE_FAIL(waveOutRestart, 1, 5)
WAVE_FAIL(waveOutSetVolume, 2, 5)
WAVE_FAIL(waveOutUnprepareHeader, 3, 5)
WAVE_FAIL(waveOutWrite, 3, 5)

// ---------------------------------------------------------------------------
// OLE32, DSOUND
// ---------------------------------------------------------------------------
WIN32_IMPORT(ole32, CoInitialize)   { return_stdcall(cpu, 0, 1); }
WIN32_IMPORT(ole32, CoUninitialize) { return_stdcall_void(cpu, 0); }

// One device: the default output, which has no GUID.
WIN32_IMPORT(dsound, DirectSoundEnumerateA) {
    static const char description[] = "Primary Sound Driver";
    uint32_t callback = ARG32(0), text = guest_alloc(sizeof(description) + 1);
    if (!callback || !text) { return_stdcall(cpu, 0x80070057u, 2); return; }
    memcpy(recomp_ptr(text), description, sizeof(description));
    recomp_write8(text + sizeof(description), 0);
    uint32_t args[] = { 0, text, text + sizeof(description), ARG32(1) };
    recomp_call_guest(cpu, callback, 4, args);
    guest_free(text);
    return_stdcall(cpu, 0, 2);
}
