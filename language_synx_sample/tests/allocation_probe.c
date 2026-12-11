#include <stdio.h>
#include <stdlib.h>
#ifdef COMPILER_PROBE
#include <process.h>
#define probe_exit _exit
#else
#include <windows.h>
#define probe_exit ExitProcess
#endif

static void *live[2048];
static size_t live_count;
static unsigned attempts;
static unsigned fail_at;
#ifdef COLLECTION_CLEANUP_PROBE
static void check_collection_cleanup_checkpoint(size_t count, size_t size);
#endif
#ifdef COLLECTION_REPLACEMENT_PROBE
static void check_collection_replacement_checkpoint(size_t count, size_t size);
static void check_collection_replacement_failure(void);
#endif
#ifdef EXPECT_EMPTY_BEFORE_CALLOC_AFTER
static int scope_checkpoint_seen;
#endif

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
    probe_exit(96);
    return NULL;
}

static void *probe_malloc(size_t size) {
#ifdef COLLECTION_REPLACEMENT_PROBE
    if (attempts + 1 == fail_at)
        check_collection_replacement_failure();
#endif
#ifdef EXPECT_ONLY_OWNER_BEFORE_WEAK_AFTER
    if (attempts == EXPECT_ONLY_OWNER_BEFORE_WEAK_AFTER && live_count != 1) {
        fputs("old weak block survived scope exit\n", stderr);
        ExitProcess(95);
    }
#endif
    return ++attempts == fail_at ? NULL : track(malloc(size));
}

static void *probe_calloc(size_t count, size_t size) {
#ifdef COLLECTION_CLEANUP_PROBE
    check_collection_cleanup_checkpoint(count, size);
#endif
#ifdef COLLECTION_REPLACEMENT_PROBE
    check_collection_replacement_checkpoint(count, size);
#endif
#ifdef EXPECT_EMPTY_BEFORE_CALLOC_AFTER
    if (attempts == EXPECT_EMPTY_BEFORE_CALLOC_AFTER) {
        if (live_count) {
            fputs("live allocation after scope exit\n", stderr);
            ExitProcess(95);
        }
        scope_checkpoint_seen = 1;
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
    probe_exit(97);
}

static void check_cleanup(void) {
    for (size_t i = 0; i < sizeof(live) / sizeof(live[0]); i++) {
        if (live[i]) {
            fputs("live allocation at exit\n", stderr);
            probe_exit(98);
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

#ifdef COLLECTION_CLEANUP_PROBE
static size_t collection_checkpoints;
static const struct {
    const char *phase;
    size_t expected_live;
} collection_cleanup_checks[] = {
    {"List removeAt", 6}, /* Collection, buffer, and two strings per surviving element. */
    {"List clear", 1},
    {"Map remove", 12}, /* Collection, table, and an entry plus four strings per survivor. */
    {"Map clear", 1},
    {"Set remove", 8}, /* Collection, table, and an entry plus two strings per survivor. */
    {"Set clear", 1},
};

static void check_collection_cleanup_checkpoint(size_t count, size_t size) {
    if (count != 1 || size != sizeof(VoAllocation) + vo_class_436c65616e7570436865636b706f696e74_type.size)
        return;
    if (collection_checkpoints >= sizeof(collection_cleanup_checks) / sizeof(collection_cleanup_checks[0])) {
        fputs("unexpected collection cleanup checkpoint\n", stderr);
        probe_exit(95);
    }
    if (live_count != collection_cleanup_checks[collection_checkpoints].expected_live) {
        fprintf(stderr, "%s left %zu live allocations, expected %zu\n",
                collection_cleanup_checks[collection_checkpoints].phase, live_count,
                collection_cleanup_checks[collection_checkpoints].expected_live);
        probe_exit(95);
    }
    ++collection_checkpoints;
}
#endif

#ifdef EMBEDDED_PROBE
#include "embedded_probe.h"
#endif
#ifdef MAP_PROBE
#include "map_probe.h"
#endif
#ifdef COMPILER_PROBE
#include "compiler_cleanup_probe.h"
#endif
#ifdef MANAGED_STRUCT_PROBE
#include "managed_struct_probe.h"
#endif
#ifdef COLLECTION_REPLACEMENT_PROBE
#include "collection_replacement_probe.h"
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
#elif defined(MANAGED_STRUCT_PROBE)
    return probe_managed_struct_copy();
#else
    int status = sample_main();
#ifdef COLLECTION_REPLACEMENT_PROBE
    if (!status && replacement_phase != 4) {
        fputs("missing collection replacement checkpoint\n", stderr);
        return 95;
    }
#endif
#ifdef COLLECTION_CLEANUP_PROBE
    if (!status && collection_checkpoints != sizeof(collection_cleanup_checks) / sizeof(collection_cleanup_checks[0])) {
        fputs("missing collection cleanup checkpoint\n", stderr);
        return 95;
    }
#endif
#ifdef EXPECT_EMPTY_BEFORE_CALLOC_AFTER
    if (!status && (!scope_checkpoint_seen || attempts != EXPECT_EMPTY_BEFORE_CALLOC_AFTER + 1)) {
        fputs("expected the scope cleanup checkpoint at the final allocation\n", stderr);
        return 95;
    }
#endif
#ifdef EXPECT_ONLY_OWNER_BEFORE_WEAK_AFTER
    if (!status && attempts != EXPECT_ONLY_OWNER_BEFORE_WEAK_AFTER + 1) {
        fputs("unexpected allocation count during weak block cleanup check\n", stderr);
        return 95;
    }
#endif
    return status;
#endif
}
