#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "weak key map runtime check failed at line %d: %s\n", __LINE__, #condition); \
        ExitProcess(95); \
    } \
} while (0)

static vo_map_entry_1 weak_key_stage(VoObject *target, const char *value) {
    vo_map_entry_1 staged = {0};
    staged.key = vo_weak_from_owner(target);
    vo_string_append(&staged.value, vo_string_literal(value));
    return staged;
}

static unsigned cascade_releases;

static void release_cascade_value(VoObject *object) {
    (void)object;
    ++cascade_releases;
}

static void install_cascade_entry(VoValueMap *map, VoObject *key, VoObject *child) {
    vo_map_entry_1 staged = weak_key_stage(key, "cascade");
    staged.header.owned = child;
    VoWeakControl *weak = staged.key;
    CHECK(vo_map_put_weak_key(map, &staged.header, 1, offsetof(vo_map_entry_1, weak_entry), &weak) == VO_EMBED_OK);
    CHECK(!weak);
    vo_link_child(&map->header, child);
}

static void probe_cascade_traversal(void) {
    static const VoTypeInfo target_type = {sizeof(VoObject)};
    static const VoTypeInfo value_type = {sizeof(VoObject), release_cascade_value};
    VoOwner root_owner, map_owner, list_owner;
    VoObject *root = vo_new_owner(&root_owner, &target_type);
    VoValueMap *map = vo_map_new_owner(&map_owner, &vo_map_type_1);
    vo_link_child(root, &map->header);
    vo_disarm_owner(&map_owner);
    VoObject *key = vo_allocate_object(&target_type);
    VoObject *value = vo_allocate_object(&value_type);
    CHECK(key && value);
    vo_link_child(root, key);
    VoEmbeddedList *list = vo_list_new_owner(&list_owner, &value_type);
    vo_link_child(value, &list->header);
    vo_disarm_owner(&list_owner);
    CHECK(vo_list_append(list, NULL) == VO_EMBED_OK);
    CHECK(vo_list_append(list, NULL) == VO_EMBED_OK);
    install_cascade_entry(map, key, value);
    unsigned before = cascade_releases;
    vo_release_owner();
    CHECK(cascade_releases == before + 3 && live_count == 0 && !vo_owners);

    VoObject *external = vo_new_owner(&root_owner, &target_type);
    map = vo_map_new_owner(&map_owner, &vo_map_type_1);
    VoObject *first = vo_allocate_object(&value_type);
    VoObject *nested_key = vo_allocate_object(&target_type);
    VoObject *second = vo_allocate_object(&value_type);
    CHECK(first && nested_key && second);
    vo_link_child(first, nested_key);
    install_cascade_entry(map, external, first);
    install_cascade_entry(map, nested_key, second);
    before = cascade_releases;
    vo_map_clear(map);
    CHECK(cascade_releases == before + 2 && !map->count && !external->weak_block);
    CHECK(live_count == 2);
    vo_release_owner();
    vo_release_owner();
    CHECK(live_count == 0 && !vo_owners);
}

/* Synthetic owned entries exercise the runtime path before the language type is enabled. */
static void probe_reentrant_expiration(void) {
    static const VoTypeInfo target_type = {sizeof(VoObject)};
    static const VoTypeInfo value_type = {sizeof(VoObject), release_cascade_value};
    VoOwner first_owner, second_owner, target_owner;
    VoValueMap *first = vo_map_new_owner(&first_owner, &vo_map_type_1);
    VoValueMap *second = vo_map_new_owner(&second_owner, &vo_map_type_1);
    size_t empty_bytes = 0;
    for (unsigned i = 0; i < 1024; ++i) {
        VoObject *target = vo_new_owner(&target_owner, &target_type);
        VoObject *first_value = vo_allocate_object(&value_type);
        VoObject *second_value = vo_allocate_object(&value_type);
        CHECK(first_value && second_value);
        vo_map_entry_1 other = weak_key_stage(target, "other");
        VoWeakControl *weak = other.key;
        CHECK(vo_map_put_weak_key(second, &other.header, 1, offsetof(vo_map_entry_1, weak_entry), &weak) == VO_EMBED_OK);
        CHECK(!weak);
        install_cascade_entry(second, first_value, second_value);
        install_cascade_entry(first, target, first_value);
        unsigned before = cascade_releases;
        unsigned allocations_before = attempts;
        fail_at = attempts + 1;
        vo_release_owner();
        fail_at = 0;
        CHECK(attempts == allocations_before);
        CHECK(cascade_releases == before + 2);
        CHECK(first->count == 0 && second->count == 0);
        CHECK(live_count == 4);
        if (!empty_bytes) empty_bytes = live_bytes;
        CHECK(live_bytes == empty_bytes);
        #ifdef VO4_RUNTIME_VALIDATE
        vo_validate_runtime(1);
        #endif
    }

    VoObject *target = vo_new_owner(&target_owner, &target_type);
    VoObject *value = vo_allocate_object(&value_type);
    CHECK(value);
    VoOwner inner_owner;
    VoValueMap *inner = vo_map_new_owner(&inner_owner, &vo_map_type_1);
    vo_link_child(value, &inner->header);
    vo_disarm_owner(&inner_owner);
    vo_map_entry_1 other = weak_key_stage(target, "nested");
    VoWeakControl *weak = other.key;
    CHECK(vo_map_put_weak_key(inner, &other.header, 1, offsetof(vo_map_entry_1, weak_entry), &weak) == VO_EMBED_OK);
    CHECK(!weak);
    install_cascade_entry(first, target, value);
    unsigned before = cascade_releases;
    vo_release_owner();
    CHECK(cascade_releases == before + 1);
    CHECK(first->count == 0 && second->count == 0 && live_count == 4 && live_bytes == empty_bytes);
    #ifdef VO4_RUNTIME_VALIDATE
    vo_validate_runtime(1);
    #endif
    vo_release_owner();
    vo_release_owner();
    CHECK(live_count == 0 && !vo_owners);

    target = vo_new_owner(&target_owner, &target_type);
    VoValueMap *short_map = vo_map_new_owner(&first_owner, &vo_map_type_1);
    value = vo_allocate_object(&value_type);
    CHECK(value);
    install_cascade_entry(short_map, target, value);
    weak = vo_weak_from_owner(value);
    before = cascade_releases;
    vo_release_owner();
    CHECK(cascade_releases == before + 1 && !vo_weak_target(weak) && target->weak_block == NULL);
    vo_weak_release(weak);
    CHECK(live_count == 1);
    vo_release_owner();
    CHECK(live_count == 0 && !vo_owners);
}

static int probe_weak_key_map(void) {
    probe_reentrant_expiration();
    probe_cascade_traversal();
    static const VoTypeInfo target_type = {sizeof(VoObject)};
    const size_t offset = offsetof(vo_map_entry_1, weak_entry);
    VoOwner map_owner, target_owner;
    VoValueMap *map = vo_map_new_owner(&map_owner, &vo_map_type_1);
    size_t empty_bytes = 0;
    for (unsigned i = 0; i < 4096; ++i) {
        VoObject *target = vo_new_owner(&target_owner, &target_type);
        vo_map_entry_1 staged = weak_key_stage(target, "dynamic value");
        VoWeakControl *weak = staged.key;
        CHECK(vo_map_put_weak_key(map, &staged.header, 0, offset, &weak) == VO_EMBED_OK && !weak);
        CHECK(map->count == 1 && map->capacity == 8 && target->weak_block->weak_count == 1);
        vo_release_owner();
        CHECK(map->count == 0 && map->capacity == 8 && live_count == 2);
        if (!empty_bytes) empty_bytes = live_bytes;
        CHECK(live_bytes == empty_bytes);
    }

    VoOwner owners[5];
    VoObject *targets[5];
    for (size_t i = 0; i < 4; ++i) {
        targets[i] = vo_new_owner(&owners[i], &target_type);
        vo_map_entry_1 staged = weak_key_stage(targets[i], "original");
        VoWeakControl *weak = staged.key;
        CHECK(vo_map_put_weak_key(map, &staged.header, 0, offset, &weak) == VO_EMBED_OK && !weak);
    }
    CHECK(map->count == 4 && map->capacity == 8);
    vo_map_entry_1 update = weak_key_stage(targets[0], "replacement");
    VoWeakControl *update_weak = update.key;
    size_t before = live_count, before_bytes = live_bytes;
    fail_at = attempts + 1;
    CHECK(vo_map_put_weak_key(map, &update.header, 0, offset, &update_weak) == VO_EMBED_NO_MEMORY);
    fail_at = 0;
    CHECK(update_weak && live_count == before && live_bytes == before_bytes);
    CHECK(vo_string_equal(((vo_map_entry_1 *)vo_map_at(map, &update_weak))->value, vo_string_literal("original")));
    CHECK(vo_map_put_weak_key(map, &update.header, 0, offset, &update_weak) == VO_EMBED_OK && !update_weak);
    VoWeakControl *key = targets[0]->weak_block;
    CHECK(vo_string_equal(((vo_map_entry_1 *)vo_map_at(map, &key))->value, vo_string_literal("replacement")));
    CHECK(targets[0]->weak_block->weak_count == 1 && map->count == 4);

    targets[4] = vo_new_owner(&owners[4], &target_type);
    vo_map_entry_1 fifth = weak_key_stage(targets[4], "fifth");
    VoWeakControl *fifth_weak = fifth.key;
    before = live_count;
    before_bytes = live_bytes;
    VoMapEntry **table = map->table;
    for (unsigned failure = 1; failure <= 3; ++failure) {
        fail_at = attempts + failure;
        CHECK(vo_map_put_weak_key(map, &fifth.header, 0, offset, &fifth_weak) == VO_EMBED_NO_MEMORY);
        fail_at = 0;
        CHECK(fifth_weak && map->table == table && map->count == 4 && map->capacity == 8);
        CHECK(live_count == before && live_bytes == before_bytes && !vo_map_at(map, &fifth_weak));
    }
    CHECK(vo_map_put_weak_key(map, &fifth.header, 0, offset, &fifth_weak) == VO_EMBED_OK && !fifth_weak);
    CHECK(map->count == 5 && map->capacity == 16);
    for (size_t i = 0; i < 5; ++i)
        vo_release_owner();
    CHECK(map->count == 0 && live_count == 2);
    vo_release_owner();
    CHECK(live_count == 0 && !vo_owners);
    return 0;
}
