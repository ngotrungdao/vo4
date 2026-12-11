#ifndef VO4_PACKAGE_MANIFEST_H
#define VO4_PACKAGE_MANIFEST_H

#include "vendor/tomlc17/tomlc17.h"

typedef struct Vo4Manifest {
    toml_result_t document;
    const char *name;
    const char *kind;
    const char *version;
    const char *entry;
    toml_datum_t dependencies;
} Vo4Manifest;

int vo4_parse_manifest(Vo4Manifest *manifest, const char *path, const char *text, int length);
void vo4_free_manifest(Vo4Manifest *manifest);

#endif
