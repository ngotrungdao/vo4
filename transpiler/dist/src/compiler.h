#ifndef VO4_COMPILER_H
#define VO4_COMPILER_H

#include <stdio.h>

typedef struct Vo4Source {
    const char *path;
    const char *text;
} Vo4Source;

typedef int (*Vo4LoadModule)(void *context, const char *name, const Vo4Source **sources, size_t *count);

int vo4_generate(const char *path, const char *source, FILE *output, int require_main);
int vo4_generate_sources(const Vo4Source *sources, size_t count, FILE *output, int require_main);
int vo4_generate_project(const Vo4Source *sources, size_t count, FILE *output, int require_main,
                         Vo4LoadModule load_module, void *context);

#endif
