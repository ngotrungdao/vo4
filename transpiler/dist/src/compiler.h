#ifndef VO4_COMPILER_H
#define VO4_COMPILER_H

#include <stdio.h>

typedef struct Vo4Source {
    const char *path;
    const char *text;
} Vo4Source;

typedef int (*Vo4LoadModule)(void *context, const char *name, const Vo4Source **sources, size_t *count);
typedef const void *(*Vo4ResolvePackage)(void *context, const void *requester, const char *module);
typedef int (*Vo4LoadScopedModule)(void *context, const void *package, const char *module,
                                   const Vo4Source **sources, size_t *count);

int vo4_generate(const char *path, const char *source, FILE *output, int require_main);
int vo4_generate_sources(const Vo4Source *sources, size_t count, FILE *output, int require_main);
int vo4_generate_project(const Vo4Source *sources, size_t count, FILE *output, int require_main,
                         Vo4LoadModule load_module, void *context);
int vo4_generate_scoped_project(const Vo4Source *sources, size_t count, FILE *output, int require_main,
                                const void *entry_package, Vo4ResolvePackage resolve_package,
                                Vo4LoadScopedModule load_module, void *context);
int vo4_valid_module_name(const char *name);

#endif
