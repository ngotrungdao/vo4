#include "../../transpiler/dist/src/package_manifest.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *blocks[4096];
static int live, calls, fail_at, invalid_free;

static void *tracked_realloc(void *ptr, size_t size) {
    int index = -1;
    if (ptr) {
        for (int i = 0; i < live; i++)
            if (blocks[i] == ptr) {
                index = i;
                break;
            }
        if (index < 0) {
            invalid_free = 1;
            return NULL;
        }
    }
    if (++calls == fail_at)
        return NULL;
    void *result = realloc(ptr, size);
    if (result) {
        if (index < 0) {
            if (live == (int)(sizeof(blocks) / sizeof(*blocks))) {
                fprintf(stderr, "allocation tracker capacity exceeded\n");
                exit(1);
            }
            index = live++;
        }
        blocks[index] = result;
    }
    return result;
}

static void tracked_free(void *ptr) {
    if (!ptr)
        return;
    for (int i = 0; i < live; i++) {
        if (blocks[i] == ptr) {
            blocks[i] = blocks[--live];
            free(ptr);
            return;
        }
    }
    invalid_free = 1;
}

static int allocation_sweep(const char *text, int valid) {
    int total = 0;
    for (int failure = 0;; failure++) {
        calls = 0;
        fail_at = failure;
        invalid_free = 0;
        toml_result_t parsed = toml_parse(text, (int)strlen(text));
        int ok = parsed.ok;
        toml_free(parsed);
        if (live || invalid_free || (failure == 0 && ok != valid) ||
            (failure != 0 && ok)) {
            fprintf(stderr, "TOML allocation failure %d: ok=%d live=%d invalid=%d\n",
                    failure, ok, live, invalid_free);
            return 0;
        }
        if (!failure)
            total = calls;
        else if (failure == total)
            return 1;
        if (!total)
            return 1;
    }
}

static int accepts(const char *text, int expected) {
    Vo4Manifest manifest;
    int result = vo4_parse_manifest(&manifest, "test.toml", text, (int)strlen(text));
    if (result)
        vo4_free_manifest(&manifest);
    if (result != expected) {
        fprintf(stderr, "manifest acceptance mismatch: expected %d, got %d\n", expected, result);
        return 0;
    }
    return 1;
}

int main(void) {
    const char *valid =
        "[package]\nname = 'shop'\nkind = 'application'\n"
        "version = '0.1.0'\nentry = 'src/shop/main.vo4'\n"
        "[dependencies.geometry]\npath = '../geometry'\n";
    const char *inline_valid =
        "[package]\nname = 'lib'\nkind = 'library'\n"
        "[dependencies]\nother = { path = '../other' }\n";
    const char *bad[] = {
        "[package]\nname = 'bad'\nkind = 'application'\nunknown = 1\n",
        "[package]\nname = 'bad'\nkind = 'library'\nentry = 'src/bad/main.vo4'\n",
        "[package]\nname = 'bad'\nkind = 7\n",
        "[package]\nname = 'bad'\nkind = 'application'\n[dependencies]\nx = { path = '' }\n",
        "[package]\nname = 'bad'\nkind = 'application'\n[dependencies]\nx = { path = '../x', typo = 1 }\n",
        "[package]\nname = 'bad'\nkind = 'application'\nname = 'again'\n",
        "[package]\nname = \"bad\\u0000name\"\nkind = 'application'\n",
        "[package]\nname = 'bad\xff'\nkind = 'application'\n",
        "[package]\nname = '\xc0\xaf'\nkind = 'application'\n",
        "[package]\nname = '\xed\xa0\x80'\nkind = 'application'\n",
        "[package]\nname = '\xf4\x90\x80\x80'\nkind = 'application'\n"
    };
    if (!accepts(valid, 1) || !accepts(inline_valid, 1))
        return 1;
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
        if (!accepts(bad[i], 0))
            return 1;
    toml_option_t options = toml_default_option();
    options.mem_realloc = tracked_realloc;
    options.mem_free = tracked_free;
    toml_set_option(options);
    const char *allocation_cases[] = {
        "root = [{ a = [1, { b = [2, 3] }] }, { c = 4 }]\n",
        "root = [{ a = [1, { b = [2, 3] }] }, { c = 4 }\n",
        "root = { a = [1, 2], a = { b = [3] } }\n",
        "root = [1]\nroot.child = { x = [2] }\n",
        "root = { a = [1, { b = [2, 3] }] }\nroot = [4]\n"
    };
    for (size_t i = 0; i < sizeof(allocation_cases) / sizeof(*allocation_cases); i++)
        if (!allocation_sweep(allocation_cases[i], i == 0))
            return 1;
    toml_set_option(toml_default_option());
    puts("PASS package manifest schema");
    return 0;
}
