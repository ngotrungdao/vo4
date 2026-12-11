#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>
#include "compiler.h"
#include "package_build.h"

static int has_extension(const wchar_t *path, const wchar_t *extension) {
    size_t length = wcslen(path), suffix = wcslen(extension);
    return length > suffix && wcscmp(path + length - suffix, extension) == 0;
}

static wchar_t *with_extension(const wchar_t *path, const wchar_t *extension) {
    size_t base = wcslen(path) - 4;
    wchar_t *result = malloc((base + wcslen(extension) + 1) * sizeof(*result));
    if (result) {
        memcpy(result, path, base * sizeof(*result));
        wcscpy(result + base, extension);
    }
    return result;
}

static char *read_source(const wchar_t *path) {
    FILE *file = _wfopen(path, L"rb");
    char *source = NULL;
    long length;
    if (!file)
        return NULL;
    if (!fseek(file, 0, SEEK_END) && (length = ftell(file)) >= 0 && !fseek(file, 0, SEEK_SET)) {
        source = malloc((size_t)length + 1);
        if (source) {
            if (fread(source, 1, (size_t)length, file) != (size_t)length ||
                memchr(source, 0, (size_t)length)) {
                free(source);
                source = NULL;
            } else {
                source[length] = 0;
            }
        }
    }
    fclose(file);
    return source;
}

static int save_c(FILE *generated, const wchar_t *path) {
    char bytes[8192];
    size_t count;
    int ok = 1;
    FILE *file = _wfopen(path, L"wb");
    if (!file)
        return 0;
    rewind(generated);
    while ((count = fread(bytes, 1, sizeof(bytes), generated)) != 0) {
        if (fwrite(bytes, 1, count, file) != count) {
            ok = 0;
            break;
        }
    }
    if (ferror(generated))
        ok = 0;
    if (fclose(file))
        ok = 0;
    return ok;
}

static int build_executable(const wchar_t *c_path, const wchar_t *exe_path) {
    static wchar_t backend[32768];
    static wchar_t command[32768];
    wchar_t directory[MAX_PATH], input[MAX_PATH], binary[MAX_PATH];
    const wchar_t *input_leaf, *binary_leaf;
    wchar_t *leaf;
    DWORD length = GetModuleFileNameW(NULL, backend, sizeof(backend) / sizeof(*backend));
    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION child;
    DWORD status = 1;
    if (!length || length >= sizeof(backend) / sizeof(*backend))
        return 0;
    leaf = wcsrchr(backend, L'\\');
    if (!leaf || (size_t)(leaf - backend) + 13 >= sizeof(backend) / sizeof(*backend))
        return 0;
    wcscpy(leaf + 1, L"tcc\\tcc.exe");
    length = GetTempPathW(MAX_PATH, directory);
    if (!length || length >= MAX_PATH || !GetTempFileNameW(directory, L"voc", 0, input))
        return 0;
    if (!GetTempFileNameW(directory, L"vox", 0, binary)) {
        DeleteFileW(input);
        return 0;
    }
    input_leaf = wcsrchr(input, L'\\') + 1;
    binary_leaf = wcsrchr(binary, L'\\') + 1;
    if (!CopyFileW(c_path, input, FALSE))
        goto cleanup;
    if (_swprintf_c(command, sizeof(command) / sizeof(*command),
                    L"\"%ls\" -std=c99 -Wl,--dynamicbase -o \"%ls\" -x c \"%ls\"",
                    backend, binary_leaf, input_leaf) < 0)
        goto cleanup;
    startup.cb = sizeof(startup);
    if (!CreateProcessW(backend, command, NULL, NULL, FALSE, 0, NULL, directory, &startup, &child)) {
        fprintf(stderr, "could not start bundled TCC (Windows error %lu)\n", GetLastError());
        goto cleanup;
    }
    if (WaitForSingleObject(child.hProcess, INFINITE) == WAIT_OBJECT_0)
        GetExitCodeProcess(child.hProcess, &status);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    if (status == 0 && !MoveFileExW(binary, exe_path, MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING)) {
        fprintf(stderr, "could not save executable (Windows error %lu)\n", GetLastError());
        status = 1;
    }
cleanup:
    DeleteFileW(input);
    DeleteFileW(binary);
    return status == 0;
}

static char *utf8_path(const wchar_t *path) {
    int length = WideCharToMultiByte(CP_UTF8, 0, path, -1, NULL, 0, NULL, NULL);
    char *result = length ? malloc((size_t)length) : NULL;
    if (result && !WideCharToMultiByte(CP_UTF8, 0, path, -1, result, length, NULL, NULL)) {
        free(result);
        return NULL;
    }
    return result;
}

typedef struct LoadedModule {
    Vo4Source *files;
    size_t count;
    struct LoadedModule *next;
} LoadedModule;

typedef struct ProjectSources {
    wchar_t root[32768];
    LoadedModule *loaded;
} ProjectSources;

static int compare_source_paths(const void *left, const void *right) {
    return strcmp(((const Vo4Source *)left)->path, ((const Vo4Source *)right)->path);
}

static int load_project_module(void *context, const char *name, const Vo4Source **result, size_t *count) {
    ProjectSources *project = context;
    wchar_t directory[32768], path[32768];
    int root_size = (int)wcslen(project->root);
    if (root_size + 2 >= 32768)
        return 0;
    wcscpy(directory, project->root);
    directory[root_size++] = L'\\';
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, directory + root_size,
                             32768 - root_size))
        return 0;
    size_t directory_size = wcslen(directory);
    if (directory_size + 7 >= 32768)
        return 0;
    wcscpy(path, directory);
    wcscat(path, L"\\*.vo4");
    WIN32_FIND_DATAW entry;
    HANDLE search = FindFirstFileW(path, &entry);
    if (search == INVALID_HANDLE_VALUE)
        return 0;
    LoadedModule *batch = calloc(1, sizeof(*batch));
    if (!batch) {
        FindClose(search);
        return 0;
    }
    batch->next = project->loaded;
    project->loaded = batch;
    size_t capacity = 0;
    int ok = 1;
    do {
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !has_extension(entry.cFileName, L".vo4"))
            continue;
        if (batch->count == capacity) {
            if (capacity > SIZE_MAX / sizeof(*batch->files) / 2) {
                ok = 0;
                break;
            }
            capacity = capacity ? capacity * 2 : 8;
            Vo4Source *grown = realloc(batch->files, capacity * sizeof(*grown));
            if (!grown) {
                ok = 0;
                break;
            }
            batch->files = grown;
        }
        if (directory_size + wcslen(entry.cFileName) + 2 > 32768) {
            ok = 0;
            break;
        }
        wcscpy(path, directory);
        wcscat(path, L"\\");
        wcscat(path, entry.cFileName);
        Vo4Source *source = &batch->files[batch->count++];
        source->path = utf8_path(path);
        source->text = read_source(path);
        if (!source->path || !source->text) {
            ok = 0;
            break;
        }
    } while (FindNextFileW(search, &entry));
    if (ok && GetLastError() != ERROR_NO_MORE_FILES)
        ok = 0;
    FindClose(search);
    if (!ok || !batch->count)
        return 0;
    qsort(batch->files, batch->count, sizeof(*batch->files), compare_source_paths);
    *result = batch->files;
    *count = batch->count;
    return 1;
}

static void release_sources(Vo4Source *sources, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        free((void *)sources[i].text);
        free((void *)sources[i].path);
    }
    free(sources);
}

static int compile_file(int argc, wchar_t **argv) {
    int emit_only = argc > 1 && wcscmp(argv[1], L"--emit-c") == 0;
    int first = emit_only ? 2 : 1;
    int status = 1;
    int end = argc;
    wchar_t *c_path = NULL, *exe_path = NULL;
    const wchar_t *destination = NULL;
    Vo4Source *sources = NULL;
    ProjectSources project = {0};
    wchar_t full_path[32768];
    wchar_t temp_directory[MAX_PATH], temp_path[MAX_PATH] = L"";
    FILE *generated = NULL;
    if (emit_only && argc > first + 1 && has_extension(argv[argc - 1], L".c"))
        destination = argv[--end];
    if (end <= first)
        goto usage;
    for (int i = first; i < end; ++i)
        if (!has_extension(argv[i], L".vo4"))
            goto usage;
    sources = calloc((size_t)(end - first), sizeof(*sources));
    if (!sources) {
        fputs("could not allocate input list\n", stderr);
        goto cleanup;
    }
    for (int i = first; i < end; ++i) {
        Vo4Source *source = &sources[i - first];
        DWORD size = GetFullPathNameW(argv[i], 32768, full_path, NULL);
        if (size && size < 32768) {
            source->path = utf8_path(full_path);
            source->text = read_source(full_path);
        }
        if (!source->path || !source->text) {
            fprintf(stderr, "%s: could not read source\n", source->path ? source->path : "<source>");
            goto cleanup;
        }
        if (i == first) {
            wcscpy(project.root, full_path);
            wchar_t *end = wcsrchr(project.root, L'\\');
            if (end) {
                *end = 0;
                end = wcsrchr(project.root, L'\\');
                if (end)
                    *end = 0;
            }
        }
    }
    c_path = with_extension(argv[first], L".c");
    exe_path = emit_only ? NULL : with_extension(argv[first], L".exe");
    DWORD length = GetTempPathW(MAX_PATH, temp_directory);
    if (length && length < MAX_PATH && GetTempFileNameW(temp_directory, L"vo4", 0, temp_path))
        generated = _wfopen(temp_path, L"w+b");
    if (!destination)
        destination = c_path;
    if (!generated || !destination || (!emit_only && !exe_path)) {
        fprintf(stderr, "%s: could not prepare compiler output\n", sources[0].path);
    } else if (vo4_generate_project(sources, (size_t)(end - first), generated, !emit_only,
                                    load_project_module, &project)) {
        if (!save_c(generated, destination)) {
            fputs("could not save the generated C file\n", stderr);
        } else if (emit_only || build_executable(destination, exe_path)) {
            status = 0;
        } else {
            fputs("TCC failed to build the executable. The generated C file was retained.\n", stderr);
        }
    }
cleanup:
    if (generated)
        fclose(generated);
    if (*temp_path)
        DeleteFileW(temp_path);
    if (sources)
        release_sources(sources, (size_t)(end - first));
    while (project.loaded) {
        LoadedModule *batch = project.loaded;
        project.loaded = batch->next;
        release_sources(batch->files, batch->count);
        free(batch);
    }
    free(c_path);
    free(exe_path);
    return status;
usage:
    fputs("usage: vo4c source.vo4 [more.vo4 ...]\n"
          "       vo4c --emit-c source.vo4 [more.vo4 ...] [output.c]\n", stderr);
    return 2;
}

int main(void) {
    int argc, status;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        return 1;
    if (argc > 1 && wcscmp(argv[1], L"build") == 0) {
        if (argc != 2) {
            fputs("usage: vo4c build\n", stderr);
            status = 2;
        } else {
            status = vo4_build_package(build_executable);
        }
    } else {
        status = compile_file(argc, argv);
    }
    LocalFree(argv);
    return status;
}
