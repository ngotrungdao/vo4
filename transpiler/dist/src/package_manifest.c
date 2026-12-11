#include "package_manifest.h"
#include <stdio.h>
#include <string.h>

static int known_key(const char *key, int length, const char *const *allowed, int count) {
    for (int i = 0; i < count; i++)
        if (strlen(allowed[i]) == (size_t)length && memcmp(key, allowed[i], (size_t)length) == 0)
            return 1;
    return 0;
}

static int check_keys(toml_datum_t table, const char *path, const char *section,
                      const char *const *allowed, int count) {
    for (int i = 0; i < table.u.tab.size; i++) {
        const char *key = table.u.tab.key[i];
        int length = table.u.tab.len[i];
        if (!known_key(key, length, allowed, count)) {
            fprintf(stderr, "%s: unknown field in %s: %.*s\n", path, section, length, key);
            return 0;
        }
    }
    return 1;
}

static int string_field(toml_datum_t table, const char *key, const char *path,
                        const char *section, int required, int nonempty, const char **value) {
    toml_datum_t field = toml_get(table, key);
    if (field.type == TOML_UNKNOWN && !required) {
        *value = NULL;
        return 1;
    }
    if (field.type != TOML_STRING || memchr(field.u.str.ptr, 0, (size_t)field.u.str.len) ||
        (nonempty && !field.u.str.len)) {
        fprintf(stderr, "%s: %s.%s must be %sstring\n",
                path, section, key, nonempty ? "a nonempty " : "a ");
        return 0;
    }
    *value = field.u.str.ptr;
    return 1;
}

int vo4_parse_manifest(Vo4Manifest *manifest, const char *path, const char *text, int length) {
    static const char *const root_keys[] = {"package", "dependencies"};
    static const char *const package_keys[] = {"name", "kind", "version", "entry"};
    static const char *const dependency_keys[] = {"path"};
    memset(manifest, 0, sizeof(*manifest));
    manifest->document = toml_parse(text, length);
    if (!manifest->document.ok) {
        fprintf(stderr, "%s: invalid TOML: %s\n", path, manifest->document.errmsg);
        return 0;
    }
    toml_datum_t root = manifest->document.toptab;
    if (!check_keys(root, path, "manifest", root_keys, 2))
        goto invalid;
    toml_datum_t package = toml_get(root, "package");
    if (package.type != TOML_TABLE) {
        fprintf(stderr, "%s: package must be a table\n", path);
        goto invalid;
    }
    if (!check_keys(package, path, "package", package_keys, 4) ||
        !string_field(package, "name", path, "package", 1, 1, &manifest->name) ||
        !string_field(package, "kind", path, "package", 1, 1, &manifest->kind) ||
        !string_field(package, "version", path, "package", 0, 0, &manifest->version) ||
        !string_field(package, "entry", path, "package", 0, 1, &manifest->entry))
        goto invalid;
    if (strcmp(manifest->kind, "application") && strcmp(manifest->kind, "library")) {
        fprintf(stderr, "%s: package.kind must be application or library\n", path);
        goto invalid;
    }
    if (manifest->entry && !strcmp(manifest->kind, "library")) {
        fprintf(stderr, "%s: package.entry is not allowed for libraries\n", path);
        goto invalid;
    }
    manifest->dependencies = toml_get(root, "dependencies");
    if (manifest->dependencies.type != TOML_UNKNOWN &&
        manifest->dependencies.type != TOML_TABLE) {
        fprintf(stderr, "%s: dependencies must be a table\n", path);
        goto invalid;
    }
    if (manifest->dependencies.type == TOML_TABLE) {
        toml_datum_t deps = manifest->dependencies;
        for (int i = 0; i < deps.u.tab.size; i++) {
            const char *name = deps.u.tab.key[i];
            int name_length = deps.u.tab.len[i];
            toml_datum_t dependency = deps.u.tab.value[i];
            const char *dependency_path;
            if (!name_length || memchr(name, 0, (size_t)name_length) ||
                dependency.type != TOML_TABLE) {
                fprintf(stderr, "%s: dependency %.*s must be a table\n", path, name_length, name);
                goto invalid;
            }
            if (!check_keys(dependency, path, name, dependency_keys, 1) ||
                !string_field(dependency, "path", path, name, 1, 1, &dependency_path))
                goto invalid;
        }
    }
    return 1;
invalid:
    vo4_free_manifest(manifest);
    return 0;
}

void vo4_free_manifest(Vo4Manifest *manifest) {
    toml_free(manifest->document);
    memset(manifest, 0, sizeof(*manifest));
}
