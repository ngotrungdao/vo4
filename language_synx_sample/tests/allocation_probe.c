#include <stdio.h>
#include <stdlib.h>
#ifdef COMPILER_PROBE
#include <process.h>
#define ExitProcess _exit
#else
#include <windows.h>
#endif

static void *live[2048];
static size_t live_count;
static unsigned attempts;
static unsigned fail_at;

static void *track(void *pointer) {
    if (!pointer)
        return NULL;
    for (size_t i = 0; i < sizeof(live) / sizeof(live[0]); i++) {
        if (!live[i]) {
            live[i] = pointer;
            ++live_count;
            return pointer;
        }
    }
    fputs("allocation probe capacity exceeded\n", stderr);
    ExitProcess(96);
    return NULL;
}

static void *probe_malloc(size_t size) {
#ifdef EXPECT_ONLY_OWNER_BEFORE_SECOND_WEAK
    if (attempts == 2 && live_count != 1) {
        fputs("old weak block survived scope exit\n", stderr);
        ExitProcess(95);
    }
#endif
    return ++attempts == fail_at ? NULL : track(malloc(size));
}

static void *probe_calloc(size_t count, size_t size) {
#ifdef EXPECT_EMPTY_BEFORE_CALLOC_AFTER
    if (attempts == EXPECT_EMPTY_BEFORE_CALLOC_AFTER && live_count) {
        fputs("live allocation after scope exit\n", stderr);
        ExitProcess(95);
    }
#endif
    return ++attempts == fail_at ? NULL : track(calloc(count, size));
}

static void probe_free(void *pointer) {
    if (!pointer)
        return;
    for (size_t i = 0; i < sizeof(live) / sizeof(live[0]); i++) {
        if (live[i] == pointer) {
            live[i] = NULL;
            --live_count;
            free(pointer);
            return;
        }
    }
    fputs("untracked or double free\n", stderr);
    ExitProcess(97);
}

static void check_cleanup(void) {
    for (size_t i = 0; i < sizeof(live) / sizeof(live[0]); i++) {
        if (live[i]) {
            fputs("live allocation at exit\n", stderr);
            ExitProcess(98);
        }
    }
}

#define malloc probe_malloc
#define calloc probe_calloc
#define free probe_free
#ifdef COMPILER_PROBE
#include "compiler.c"
#else
#define main sample_main
#include "program.c"
#undef main
#endif
#undef free
#undef calloc
#undef malloc

#ifdef EMBEDDED_PROBE
#include "embedded_probe.h"
#endif
#ifdef MAP_PROBE
#include "map_probe.h"
#endif
#ifdef COMPILER_PROBE
#include "compiler_cleanup_probe.h"
#endif

int main(int argc, char **argv) {
    if (argc > 1)
        fail_at = (unsigned)strtoul(argv[1], NULL, 10);
    if (atexit(check_cleanup))
        return 99;
#ifdef EMBEDDED_PROBE
    return probe_embedded_list();
#elif defined(MAP_PROBE)
    return probe_value_map();
#elif defined(COMPILER_PROBE)
    return probe_compiler(argc, argv);
#else
    int status = sample_main();
#ifdef EXPECT_ONLY_OWNER_BEFORE_SECOND_WEAK
    if (!status && attempts != 3) {
        fputs("expected one object and two weak block allocations\n", stderr);
        return 95;
    }
#endif
    return status;
#endif
}
