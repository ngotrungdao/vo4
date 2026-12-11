#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <stdint.h>
#include <limits.h>
#include "compiler.h"
#include "package_manifest.h"
#include "package_build.h"

#ifndef WC_ERR_INVALID_CHARS
#define WC_ERR_INVALID_CHARS 0x00000080
#endif
typedef DWORD (WINAPI *FinalPathFn)(HANDLE, LPWSTR, DWORD, DWORD);

typedef struct Package Package;
typedef struct ModuleDir ModuleDir;
struct ModuleDir {
    char *name;
    wchar_t *path;
    Vo4Source *files;
    size_t count;
    ModuleDir *next;
};
struct Package {
    wchar_t *root, *src;
    char *manifest_path;
    Vo4Manifest manifest;
    ModuleDir *modules;
    Package **deps;
    size_t dep_count;
    int loading;
    Package *next;
};
typedef struct {
    Package *packages;
} Graph;

static wchar_t *join(const wchar_t *a, const wchar_t *b) {
    size_t n = wcslen(a), m = wcslen(b);
    if (n > (SIZE_MAX / sizeof(wchar_t)) - m - 2)
        return NULL;
    wchar_t *p = malloc((n + m + 2) * sizeof(*p));
    if (p) {
        wcscpy(p, a);
        if (n && p[n - 1] != L'\\')
            p[n++] = L'\\';
        wcscpy(p + n, b);
    }
    return p;
}

static wchar_t *wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *p = n ? malloc((size_t)n * sizeof(*p)) : NULL;
    if (p && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, p, n)) {
        free(p);
        return NULL;
    }
    return p;
}

static char *utf8(const wchar_t *s) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, NULL, 0, NULL, NULL);
    char *p = n ? malloc((size_t)n) : NULL;
    if (p && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, p, n, NULL, NULL)) {
        free(p);
        return NULL;
    }
    return p;
}

static wchar_t *canonical(const wchar_t *path, int directory) {
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    FinalPathFn final_path = kernel ? (FinalPathFn)GetProcAddress(kernel, "GetFinalPathNameByHandleW") : NULL;
    if (!final_path)
        return NULL;
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, directory ? FILE_FLAG_BACKUP_SEMANTICS : 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    BY_HANDLE_FILE_INFORMATION info;
    wchar_t *result = NULL;
    if (GetFileInformationByHandle(h, &info) &&
        !!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == !!directory) {
        DWORD n = final_path(h, NULL, 0, 0);
        if (n && n < 32768) {
            result = malloc(((size_t)n + 1) * sizeof(*result));
            DWORD written = result ? final_path(h, result, n + 1, 0) : 0;
            if (result && (!written || written > n)) {
                free(result);
                result = NULL;
            } else if (result && !wcsncmp(result, L"\\\\?\\UNC\\", 8)) {
                memmove(result + 2, result + 8, (wcslen(result + 8) + 1) * sizeof(*result));
                result[0] = result[1] = L'\\';
            } else if (result && !wcsncmp(result, L"\\\\?\\", 4)) {
                memmove(result, result + 4, (wcslen(result + 4) + 1) * sizeof(*result));
            }
        }
    }
    CloseHandle(h);
    return result;
}

static int inside(const wchar_t *root, const wchar_t *path) {
    size_t n = wcslen(root);
    return wcsncmp(root, path, n) == 0 && path[n] == L'\\';
}

static char *read_file(const wchar_t *path, int *length) {
    FILE *f = _wfopen(path, L"rb");
    char *text = NULL;
    long n;
    if (!f)
        return NULL;
    if (!fseek(f, 0, SEEK_END) && (n = ftell(f)) >= 0 && n <= INT_MAX - 10 &&
        !fseek(f, 0, SEEK_SET)) {
        text = malloc((size_t)n + 1);
        if (text) {
            if (fread(text, 1, (size_t)n, f) != (size_t)n || memchr(text, 0, (size_t)n)) {
                free(text);
                text = NULL;
            } else {
                text[n] = 0;
                if (length)
                    *length = (int)n;
            }
        }
    }
    if (fclose(f) && text) {
        free(text);
        text = NULL;
    }
    return text;
}

static int relative_path(const wchar_t *p) {
    return *p && *p != L'\\' && *p != L'/' && !wcschr(p, L':');
}

static int reserved_output_name(const wchar_t *name) {
    if (!_wcsicmp(name, L"CON") || !_wcsicmp(name, L"PRN") ||
        !_wcsicmp(name, L"AUX") || !_wcsicmp(name, L"NUL"))
        return 1;
    return wcslen(name) == 4 &&
           (!_wcsnicmp(name, L"COM", 3) || !_wcsnicmp(name, L"LPT", 3)) &&
           ((name[3] >= L'1' && name[3] <= L'9') ||
            name[3] == 0x00b9 || name[3] == 0x00b2 || name[3] == 0x00b3);
}

static int has_vo4(const wchar_t *s) {
    size_t n = wcslen(s);
    return n > 4 && wcscmp(s + n - 4, L".vo4") == 0;
}

static int has_sources(const wchar_t *dir) {
    wchar_t *pattern = join(dir, L"*");
    WIN32_FIND_DATAW data;
    if (!pattern)
        return -1;
    HANDLE h = FindFirstFileW(pattern, &data);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    int found = 0;
    do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && has_vo4(data.cFileName)) {
            found = 1;
            break;
        }
    } while (FindNextFileW(h, &data));
    DWORD error = GetLastError();
    FindClose(h);
    return !found && error != ERROR_NO_MORE_FILES ? -1 : found;
}

static int discover(Package *p) {
    wchar_t *pattern = join(p->src, L"*");
    WIN32_FIND_DATAW data;
    if (!pattern)
        return 0;
    HANDLE h = FindFirstFileW(pattern, &data);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "%s: cannot enumerate src directory\n", p->manifest_path);
        return 0;
    }
    int ok = 1;
    do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            !wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L".."))
            continue;
        wchar_t *dir = join(p->src, data.cFileName);
        int present = dir ? has_sources(dir) : -1;
        if (present < 0) {
            free(dir);
            ok = 0;
            break;
        }
        if (!present) {
            free(dir);
            continue;
        }
        ModuleDir *m = calloc(1, sizeof(*m));
        if (!m || !(m->name = utf8(data.cFileName))) {
            free(m);
            free(dir);
            ok = 0;
            break;
        }
        m->path = dir;
        ModuleDir **slot = &p->modules;
        while (*slot && strcmp((*slot)->name, m->name) < 0)
            slot = &(*slot)->next;
        m->next = *slot;
        *slot = m;
    } while (FindNextFileW(h, &data));
    if (ok && GetLastError() != ERROR_NO_MORE_FILES)
        ok = 0;
    FindClose(h);
    if (!ok)
        fprintf(stderr, "%s: cannot discover modules\n", p->manifest_path);
    return ok;
}

typedef struct {
    const char *name;
    toml_datum_t value;
} Dependency;

static int compare_deps(const void *a, const void *b) {
    return strcmp(((const Dependency *)a)->name, ((const Dependency *)b)->name);
}

static Package *load_package(Graph *g, const wchar_t *path) {
    wchar_t *root = canonical(path, 1);
    if (!root) {
        char *display = utf8(path);
        fprintf(stderr, "cannot access package directory: %s\n", display ? display : "<path>");
        free(display);
        return NULL;
    }
    for (Package *p = g->packages; p; p = p->next) {
        if (!wcscmp(p->root, root)) {
            free(root);
            if (p->loading) {
                fprintf(stderr, "%s: dependency cycle\n", p->manifest_path);
                return NULL;
            }
            return p;
        }
    }
    Package *p = calloc(1, sizeof(*p));
    if (!p) {
        free(root);
        fputs("out of memory loading package\n", stderr);
        return NULL;
    }
    p->root = root;
    p->loading = 1;
    p->next = g->packages;
    g->packages = p;
    wchar_t *manifest_file = join(root, L"vo4.toml");
    wchar_t *src = join(root, L"src");
    p->manifest_path = manifest_file ? utf8(manifest_file) : NULL;
    p->src = src ? canonical(src, 1) : NULL;
    int length = 0;
    char *text = manifest_file ? read_file(manifest_file, &length) : NULL;
    free(manifest_file);
    free(src);
    if (!p->manifest_path || !p->src || !text) {
        fprintf(stderr, "%s: cannot read manifest or access src directory\n",
                p->manifest_path ? p->manifest_path : "<package>");
        free(text);
        return NULL;
    }
    int ok = vo4_parse_manifest(&p->manifest, p->manifest_path, text, length);
    free(text);
    if (!ok)
        return NULL;
    if (!vo4_valid_module_name(p->manifest.name)) {
        fprintf(stderr, "%s: invalid package name '%s'\n", p->manifest_path, p->manifest.name);
        return NULL;
    }
    if (!discover(p))
        return NULL;
    toml_datum_t deps = p->manifest.dependencies;
    if (deps.type == TOML_TABLE && deps.u.tab.size) {
        p->deps = calloc((size_t)deps.u.tab.size, sizeof(*p->deps));
        Dependency *sorted = calloc((size_t)deps.u.tab.size, sizeof(*sorted));
        if (!p->deps || !sorted) {
            free(sorted);
            fputs("out of memory loading dependencies\n", stderr);
            return NULL;
        }
        for (int i = 0; i < deps.u.tab.size; i++) {
            sorted[i].name = deps.u.tab.key[i];
            sorted[i].value = deps.u.tab.value[i];
        }
        qsort(sorted, (size_t)deps.u.tab.size, sizeof(*sorted), compare_deps);
        for (int i = 0; i < deps.u.tab.size; i++) {
            toml_datum_t d = sorted[i].value;
            toml_datum_t field = toml_get(d, "path");
            wchar_t *rel = wide(field.u.str.ptr);
            wchar_t *dep_path = rel && relative_path(rel) ? join(root, rel) : NULL;
            free(rel);
            if (!dep_path) {
                fprintf(stderr, "%s: dependency %s must have a relative path\n",
                        p->manifest_path, sorted[i].name);
                free(sorted);
                return NULL;
            }
            Package *dep = load_package(g, dep_path);
            free(dep_path);
            if (!dep) {
                free(sorted);
                return NULL;
            }
            if (strcmp(sorted[i].name, dep->manifest.name) ||
                strcmp(dep->manifest.kind, "library")) {
                fprintf(stderr, "%s: dependency %s must match a library package name\n",
                        p->manifest_path, sorted[i].name);
                free(sorted);
                return NULL;
            }
            p->deps[p->dep_count++] = dep;
        }
        free(sorted);
    }
    p->loading = 0;
    return p;
}

static int collisions(Graph *g) {
    for (Package *p = g->packages; p; p = p->next) {
        for (size_t i = 0; i <= p->dep_count; i++) {
            Package *a = i ? p->deps[i - 1] : p;
            for (ModuleDir *m = a->modules; m; m = m->next) {
                for (size_t j = i + 1; j <= p->dep_count; j++) {
                    Package *b = p->deps[j - 1];
                    if (a == b)
                        continue;
                    for (ModuleDir *n = b->modules; n; n = n->next) {
                        if (!strcmp(m->name, n->name)) {
                            fprintf(stderr, "%s: module '%s' is visible from both %s and %s\n",
                                    p->manifest_path, m->name, a->manifest_path, b->manifest_path);
                            return 0;
                        }
                    }
                }
            }
        }
    }
    return 1;
}

static const void *resolve_module(void *context, const void *requester, const char *name) {
    (void)context;
    const Package *p = requester;
    for (size_t i = 0; i <= p->dep_count; i++) {
        Package *owner = i ? p->deps[i - 1] : (Package *)p;
        for (ModuleDir *m = owner->modules; m; m = m->next)
            if (!strcmp(m->name, name))
                return owner;
    }
    return NULL;
}

static int compare_sources(const void *a, const void *b) {
    return strcmp(((const Vo4Source *)a)->path, ((const Vo4Source *)b)->path);
}

static int load_module(void *context, const void *owner, const char *name,
                       const Vo4Source **files, size_t *count) {
    (void)context;
    const Package *p = owner;
    ModuleDir *m = p->modules;
    while (m && strcmp(m->name, name))
        m = m->next;
    if (!m)
        return 0;
    if (!m->files) {
        wchar_t *pattern = join(m->path, L"*");
        WIN32_FIND_DATAW data;
        HANDLE h = pattern ? FindFirstFileW(pattern, &data) : INVALID_HANDLE_VALUE;
        free(pattern);
        if (h == INVALID_HANDLE_VALUE)
            return 0;
        int ok = 1;
        do {
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !has_vo4(data.cFileName))
                continue;
            wchar_t *path = join(m->path, data.cFileName);
            wchar_t *actual = path ? canonical(path, 0) : NULL;
            if (!actual || !inside(p->src, actual)) {
                fprintf(stderr, "%s: source in module %s is inaccessible or escapes src\n",
                        p->manifest_path, name);
                free(path);
                free(actual);
                ok = 0;
                break;
            }
            Vo4Source *grown = realloc(m->files, (m->count + 1) * sizeof(*grown));
            if (!grown) {
                free(path);
                free(actual);
                ok = 0;
                break;
            }
            m->files = grown;
            Vo4Source *s = &m->files[m->count++];
            s->path = utf8(path);
            s->text = read_file(actual, NULL);
            free(path);
            free(actual);
            if (!s->path || !s->text) {
                ok = 0;
                break;
            }
        } while (FindNextFileW(h, &data));
        if (ok && GetLastError() != ERROR_NO_MORE_FILES)
            ok = 0;
        FindClose(h);
        if (!ok || !m->count) {
            fprintf(stderr, "%s: cannot load module %s\n", p->manifest_path, name);
            return 0;
        }
        qsort(m->files, m->count, sizeof(*m->files), compare_sources);
    }
    *files = m->files;
    *count = m->count;
    return 1;
}

static void free_graph(Graph *g) {
    while (g->packages) {
        Package *p = g->packages;
        g->packages = p->next;
        while (p->modules) {
            ModuleDir *m = p->modules;
            p->modules = m->next;
            for (size_t i = 0; i < m->count; i++) {
                free((void *)m->files[i].path);
                free((void *)m->files[i].text);
            }
            free(m->files);
            free(m->name);
            free(m->path);
            free(m);
        }
        free(p->deps);
        vo4_free_manifest(&p->manifest);
        free(p->manifest_path);
        free(p->src);
        free(p->root);
        free(p);
    }
}

static int entry_sources(Graph *g, Package *p, const Vo4Source **entry_files, size_t *entry_count) {
    wchar_t *src = join(p->root, L"src");
    wchar_t *rel = p->manifest.entry ? wide(p->manifest.entry) : NULL;
    wchar_t *name = NULL, *tail = NULL;
    wchar_t full[32768];
    if (!p->manifest.entry) {
        name = wide(p->manifest.name);
        tail = name ? join(name, L"main.vo4") : NULL;
        rel = tail ? join(L"src", tail) : NULL;
    }
    wchar_t *candidate = src && rel && relative_path(rel) ? join(p->root, rel) : NULL;
    DWORD n = candidate ? GetFullPathNameW(candidate, 32768, full, NULL) : 0;
    free(candidate);
    free(rel);
    free(name);
    free(tail);
    size_t prefix = src ? wcslen(src) : 0;
    if (!n || n >= 32768 || !src || wcsncmp(src, full, prefix) || full[prefix] != L'\\') {
        fprintf(stderr, "%s: entry must be a relative file inside src/<module>\n", p->manifest_path);
        free(src);
        return 0;
    }
    free(src);
    wchar_t *module = full + prefix + 1;
    wchar_t *leaf = wcschr(module, L'\\');
    if (!leaf || !leaf[1] || wcschr(leaf + 1, L'\\') || !has_vo4(leaf + 1)) {
        fprintf(stderr, "%s: entry must be directly inside src/<module> and end in .vo4\n",
                p->manifest_path);
        return 0;
    }
    *leaf++ = 0;
    char *module_name = utf8(module);
    char *filename = utf8(leaf);
    const Vo4Source *files = NULL;
    size_t count = 0;
    int ok = module_name && filename && vo4_valid_module_name(module_name) &&
             load_module(g, p, module_name, &files, &count);
    if (ok) {
        ok = 0;
        for (size_t i = 0; i < count; i++) {
            const char *part = strrchr(files[i].path, '\\');
            if (part && !strcmp(part + 1, filename)) {
                *entry_files = files;
                *entry_count = count;
                ok = 1;
                break;
            }
        }
    }
    if (!ok)
        fprintf(stderr, "%s: application entry does not name an accessible source file\n",
                p->manifest_path);
    free(module_name);
    free(filename);
    return ok;
}

int vo4_build_package(int (*build_executable)(const wchar_t *, const wchar_t *)) {
    Graph graph = {0};
    int status = 1, committed = 0;
    wchar_t cwd[32768], temp_c[MAX_PATH] = L"", temp_exe[MAX_PATH] = L"";
    wchar_t *root = NULL, *build = NULL, *lock_path = NULL, *output = NULL, *name = NULL;
    HANDLE lock = INVALID_HANDLE_VALUE;
    FILE *generated = NULL;
    char *display = NULL;
    DWORD n = GetCurrentDirectoryW(32768, cwd);
    if (!n || n >= 32768 || !(root = canonical(cwd, 1)) ||
        !(build = join(root, L"build")) || !(lock_path = join(build, L".vo4-build.lock"))) {
        fputs("cannot prepare package build directory\n", stderr);
        goto cleanup;
    }
    if (!CreateDirectoryW(build, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        fprintf(stderr, "cannot create build directory (Windows error %lu)\n", GetLastError());
        goto cleanup;
    }
    lock = CreateFileW(lock_path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS,
                       FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (lock == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "cannot lock package build (another build may be running; Windows error %lu)\n",
                GetLastError());
        goto cleanup;
    }
    Package *p = load_package(&graph, root);
    if (!p)
        goto cleanup;
    if (strcmp(p->manifest.kind, "application")) {
        fprintf(stderr, "%s: standalone library builds are not supported\n", p->manifest_path);
        goto cleanup;
    }
    name = wide(p->manifest.name);
    if (!name || reserved_output_name(name)) {
        fprintf(stderr, "%s: package name cannot be used as an executable name on Windows\n",
                p->manifest_path);
        goto cleanup;
    }
    wchar_t *exe_name = name ? malloc((wcslen(name) + 5) * sizeof(*exe_name)) : NULL;
    if (exe_name) {
        wcscpy(exe_name, name);
        wcscat(exe_name, L".exe");
        output = join(build, exe_name);
    }
    free(exe_name);
    if (!output) {
        fputs("cannot prepare executable path\n", stderr);
        goto cleanup;
    }
    WIN32_FIND_DATAW existing;
    HANDLE found = FindFirstFileW(output, &existing);
    if (found != INVALID_HANDLE_VALUE) {
        const wchar_t *leaf = wcsrchr(output, L'\\');
        int conflict = (existing.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                       !leaf || wcscmp(leaf + 1, existing.cFileName);
        FindClose(found);
        if (conflict) {
            fprintf(stderr, "%s: executable name conflicts with an existing filesystem entry\n",
                    p->manifest_path);
            goto cleanup;
        }
    } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
        fprintf(stderr, "%s: cannot check executable destination (Windows error %lu)\n",
                p->manifest_path, GetLastError());
        goto cleanup;
    }
    if (!collisions(&graph))
        goto cleanup;
    const Vo4Source *entry = NULL;
    size_t entry_count = 0;
    if (!entry_sources(&graph, p, &entry, &entry_count))
        goto cleanup;
    if (!GetTempFileNameW(build, L"voc", 0, temp_c) ||
        !GetTempFileNameW(build, L"vox", 0, temp_exe) ||
        !(generated = _wfopen(temp_c, L"w+b"))) {
        fputs("cannot create temporary build files\n", stderr);
        goto cleanup;
    }
    if (!vo4_generate_scoped_project(entry, entry_count, generated, 1, p, resolve_module, load_module, &graph))
        goto cleanup;
    if (fclose(generated)) {
        generated = NULL;
        fputs("cannot finish generated C file\n", stderr);
        goto cleanup;
    }
    generated = NULL;
    if (!build_executable(temp_c, temp_exe)) {
        fputs("backend failed to build package\n", stderr);
        goto cleanup;
    }
    display = utf8(output);
    if (!display) {
        fputs("cannot display executable path\n", stderr);
        goto cleanup;
    }
    if (!MoveFileExW(temp_exe, output, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fprintf(stderr, "cannot replace package executable (Windows error %lu)\n", GetLastError());
        goto cleanup;
    }
    temp_exe[0] = 0;
    committed = 1;
    if (puts(display) == EOF || fflush(stdout)) {
        fputs("built executable but could not print its path\n", stderr);
        goto cleanup;
    }
    status = 0;
cleanup:
    if (generated)
        fclose(generated);
    if (*temp_c && !DeleteFileW(temp_c)) {
        fprintf(stderr, "cannot remove temporary C file (Windows error %lu)\n", GetLastError());
        status = 1;
    }
    if (*temp_exe && !DeleteFileW(temp_exe)) {
        fprintf(stderr, "cannot remove temporary executable (Windows error %lu)\n", GetLastError());
        status = 1;
    }
    if (status && !committed && output && GetFileAttributesW(output) != INVALID_FILE_ATTRIBUTES) {
        char *previous = utf8(output);
        fprintf(stderr, "previous executable preserved: %s\n", previous ? previous : "<path>");
        free(previous);
    } else if (status && !committed) {
        fputs("no executable was replaced by this build\n", stderr);
    }
    if (lock != INVALID_HANDLE_VALUE)
        CloseHandle(lock);
    free(display);
    free(name);
    free(output);
    free(lock_path);
    free(build);
    free(root);
    free_graph(&graph);
    return status;
}
