#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HANDLE live_file;
static int registered;

static int fault(const char *name) {
    const char *selected = getenv("VO4_FS_FAULT");
    return selected && !strcmp(selected, name);
}

static void check_file_handles(void) {
    if (live_file) {
        fputs("filesystem handle leaked\n", stderr);
        ExitProcess(97);
    }
}

static HANDLE WINAPI probe_create(LPCWSTR path, DWORD access, DWORD share,
                                  LPSECURITY_ATTRIBUTES security, DWORD creation,
                                  DWORD flags, HANDLE template_file) {
    if (fault("open")) {
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE result = CreateFileW(path, access, share, security, creation, flags, template_file);
    if (result != INVALID_HANDLE_VALUE) {
        if (live_file) {
            fputs("unexpected concurrent filesystem handles\n", stderr);
            ExitProcess(97);
        }
        live_file = result;
        if (!registered) {
            if (atexit(check_file_handles)) ExitProcess(99);
            registered = 1;
        }
    }
    return result;
}

static DWORD WINAPI probe_type(HANDLE handle) {
    if (fault("type")) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FILE_TYPE_UNKNOWN;
    }
    if (fault("nonseekable")) {
        SetLastError(ERROR_SUCCESS);
        return FILE_TYPE_PIPE;
    }
    return GetFileType(handle);
}

static BOOL WINAPI probe_info(HANDLE handle, LPBY_HANDLE_FILE_INFORMATION info) {
    if (fault("info")) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return GetFileInformationByHandle(handle, info);
}

static BOOL WINAPI probe_seek(HANDLE handle, LARGE_INTEGER position,
                              PLARGE_INTEGER result, DWORD method) {
    if (fault("seek")) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return SetFilePointerEx(handle, position, result, method);
}

static BOOL WINAPI probe_read(HANDLE handle, LPVOID buffer, DWORD length,
                              LPDWORD count, LPOVERLAPPED overlapped) {
    if (fault("read") || fault("read-close")) {
        if (length) ((unsigned char *)buffer)[0] = 123;
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return ReadFile(handle, buffer, length, count, overlapped);
}

static BOOL WINAPI probe_write(HANDLE handle, LPCVOID buffer, DWORD length,
                               LPDWORD count, LPOVERLAPPED overlapped) {
    if (fault("write") || fault("write-close")) {
        DWORD written = 0;
        if (length && (!WriteFile(handle, buffer, 1, &written, overlapped) || written != 1))
            ExitProcess(97);
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    if (fault("short-write") && length > 1)
        return WriteFile(handle, buffer, length - 1, count, overlapped);
    if (fault("zero-write")) {
        *count = 0;
        return TRUE;
    }
    return WriteFile(handle, buffer, length, count, overlapped);
}

static BOOL WINAPI probe_close(HANDLE handle) {
    if (handle != live_file) {
        fputs("filesystem double close or unknown handle\n", stderr);
        ExitProcess(97);
    }
    live_file = NULL;
    BOOL result = CloseHandle(handle);
    if (!result) return FALSE;
    if (fault("close") || fault("read-close") || fault("write-close")) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return TRUE;
}

#define CreateFileW probe_create
#define GetFileType probe_type
#define GetFileInformationByHandle probe_info
#define SetFilePointerEx probe_seek
#define ReadFile probe_read
#define WriteFile probe_write
#define CloseHandle probe_close
#ifdef VO4_FS_DIRECT_PROBE
#define main generated_main
#include "program.c"
#undef main
int main(void) {
    unsigned char storage[1];
    VoNativeBuffer buffer = {0};
    buffer.bytes = storage;
    buffer.length = sizeof(storage);
    const char nul_path[] = {'a', 0, 'b'};
    const char invalid_utf8[] = {(char)0xc0, (char)0xaf};
    VoFileResult nul = vo_file_read_at((VoString){nul_path, sizeof(nul_path), 0}, &buffer, 0);
    VoFileResult invalid = vo_file_read_at((VoString){invalid_utf8, sizeof(invalid_utf8), 0}, &buffer, 0);
    VoFileResult empty = vo_file_read_at((VoString){"", 0, 0}, &buffer, 0);
    VoFileResult write_nul = vo_file_write_at((VoString){nul_path, sizeof(nul_path), 0}, &buffer, 1, 0);
    VoFileResult write_invalid = vo_file_write_at((VoString){invalid_utf8, sizeof(invalid_utf8), 0}, &buffer, 1, 0);
    VoFileResult write_empty = vo_file_write_at((VoString){"", 0, 0}, &buffer, 0, 0);
    if (!nul.operation || strcmp(nul.operation, "path") || nul.code != ERROR_INVALID_NAME ||
        !invalid.operation || strcmp(invalid.operation, "path") || invalid.code != ERROR_NO_UNICODE_TRANSLATION ||
        !empty.operation || strcmp(empty.operation, "path") || empty.code != ERROR_INVALID_NAME ||
        !write_nul.operation || strcmp(write_nul.operation, "path") || write_nul.code != ERROR_INVALID_NAME ||
        !write_invalid.operation || strcmp(write_invalid.operation, "path") ||
            write_invalid.code != ERROR_NO_UNICODE_TRANSLATION ||
        !write_empty.operation || strcmp(write_empty.operation, "path") || write_empty.code != ERROR_INVALID_NAME)
        return 1;
    return 0;
}
#else
#include "allocation_probe.c"
#endif
