#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "embedded runtime check failed at line %d: %s\n", __LINE__, #condition); \
        ExitProcess(95); \
    } \
} while (0)

typedef struct TestNode {
    VoObject header;
    VoObject *child;
    VoWeakControl *observer;
    int64_t value;
} TestNode;

static VoWeakControl *invalid_before_release[2];

static void release_test_node(VoObject *object) {
    TestNode *node = (TestNode *)object;
    for (size_t i = 0; i < 2; ++i)
        CHECK(!vo_weak_target(invalid_before_release[i]));
    vo_weak_release(node->observer);
}

static const VoTypeInfo node_type = {sizeof(TestNode), release_test_node};

static int probe_embedded_list(void) {
    VoOwner owner;
    TestNode *root = vo_new_owner(&owner, &node_type);
    CHECK(vo_list_create_field(&root->header, &root->child, &node_type) == VO_EMBED_OK);
    VoEmbeddedList *list = (VoEmbeddedList *)root->child;
    VoWeakControl *first = NULL, *child = NULL, *replacement = NULL;
    VoWeakControl *cleared = NULL, *sibling = NULL;
    CHECK(vo_list_append(list, &first) == VO_EMBED_OK);
    TestNode *original = (TestNode *)vo_weak_target(first);
    original->value = 42;
    CHECK(vo_embedded_create(&original->header, &original->child, &node_type) == VO_EMBED_OK);
    child = vo_weak_acquire(original->child);
    CHECK(child);
    TestNode *descendant = (TestNode *)vo_weak_target(child);
    descendant->observer = vo_weak_acquire(&original->header);
    original->observer = vo_weak_acquire(&descendant->header);
    CHECK(descendant->observer && original->observer);
    while (list->count < list->capacity)
        CHECK(vo_list_append(list, NULL) == VO_EMBED_OK);

    const size_t count = list->count, capacity = list->capacity, live_before = live_count;
    const uint64_t version = list->version;
    VoObject **storage = list->items;
    for (unsigned stage = 1; stage <= 3; ++stage) {
        VoWeakControl *result = first;
        fail_at = attempts + stage;
        CHECK(vo_list_append(list, &result) == VO_EMBED_NO_MEMORY);
        CHECK(result == first && list->count == count && list->capacity == capacity);
        CHECK(list->items == storage && list->version == version && live_count == live_before);
        CHECK(vo_weak_target(first) == &original->header && original->value == 42);
    }
    fail_at = 0;
    CHECK(vo_list_append(list, NULL) == VO_EMBED_OK);
    CHECK(list->capacity > capacity && vo_weak_target(first) == &original->header);
    CHECK(list->items[0] == &original->header && original->value == 42);

    for (unsigned stage = 1; stage <= 2; ++stage) {
        size_t before = live_count;
        uint64_t before_version = list->version;
        fail_at = attempts + stage;
        CHECK(vo_list_replace(list, 0, &replacement) == VO_EMBED_NO_MEMORY);
        CHECK(!replacement && list->items[0] == &original->header);
        CHECK(list->version == before_version && live_count == before);
    }
    fail_at = 0;
    invalid_before_release[0] = first;
    invalid_before_release[1] = child;
    CHECK(vo_list_replace(list, 0, &replacement) == VO_EMBED_OK);
    CHECK(!vo_weak_target(first) && !vo_weak_target(child));
    invalid_before_release[0] = invalid_before_release[1] = NULL;
    CHECK(vo_list_remove(list, 0) == VO_EMBED_OK && !vo_weak_target(replacement));
    CHECK(vo_list_remove(list, list->count) == VO_EMBED_BOUNDS);
    CHECK(vo_list_observe(list, 0, &cleared) == VO_EMBED_OK);
    CHECK(vo_list_observe(list, 1, &sibling) == VO_EMBED_OK);
    invalid_before_release[0] = cleared;
    invalid_before_release[1] = sibling;
    CHECK(vo_list_clear(list) == VO_EMBED_OK && list->count == 0);
    invalid_before_release[0] = invalid_before_release[1] = NULL;
    CHECK(!vo_weak_target(cleared) && !vo_weak_target(sibling));
    CHECK(vo_list_append(list, NULL) == VO_EMBED_OK);
    list->version = UINT64_MAX;
    CHECK(vo_list_clear(list) == VO_EMBED_LIMIT && list->count == 1);
    CHECK(vo_list_append(list, NULL) == VO_EMBED_LIMIT);
    vo_release_owner();
    CHECK(live_count == 5);
    vo_weak_release(first);
    vo_weak_release(child);
    vo_weak_release(replacement);
    vo_weak_release(cleared);
    vo_weak_release(sibling);

    root = vo_new_owner(&owner, &node_type);
    TestNode *tail = root;
    for (int i = 0; i < 1024; ++i) {
        CHECK(vo_embedded_create(&tail->header, &tail->child, &node_type) == VO_EMBED_OK);
        tail = (TestNode *)tail->child;
    }
    child = vo_weak_acquire(&tail->header);
    CHECK(child);
    vo_release_owner();
    CHECK(!vo_weak_target(child) && live_count == 1);
    vo_weak_release(child);

    list = vo_list_new_owner(&owner, &node_type);
    CHECK(vo_list_append(list, &first) == VO_EMBED_OK);
    vo_release_owner();
    CHECK(!vo_weak_target(first) && live_count == 1);
    vo_weak_release(first);
    CHECK(live_count == 0 && !vo_owners);
    return 0;
}

#undef CHECK
