#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "map runtime check failed at line %d: %s\n", __LINE__, #condition); \
        ExitProcess(95); \
    } \
} while (0)

typedef struct {
    VoMapEntry header;
    VoString key;
    VoString value;
} ProbeMapEntry;

/* Force all keys into the same probe chain, including across the wraparound. */
static uint64_t colliding_hash(const void *key, uint64_t seed) {
    (void)key;
    (void)seed;
    return UINT64_MAX;
}

static int same_key(const VoMapEntry *entry, const void *key) {
    return vo_string_equal(((const ProbeMapEntry *)entry)->key, *(const VoString *)key);
}

static void drop_entry(VoMapEntry *entry) {
    ProbeMapEntry *item = (ProbeMapEntry *)entry;
    vo_string_release(&item->key);
    vo_string_release(&item->value);
}

static ProbeMapEntry staged_entry(const char *key, const char *value) {
    ProbeMapEntry entry = {0};
    vo_string_append(&entry.key, vo_string_literal(key));
    vo_string_append(&entry.value, vo_string_literal(value));
    return entry;
}

static void put_entry(VoValueMap *map, const char *key, const char *value) {
    ProbeMapEntry entry = staged_entry(key, value);
    CHECK(vo_map_put(map, &entry.key, &entry.header, 0) == VO_EMBED_OK);
}

static ProbeMapEntry *find_entry(VoValueMap *map, const char *key) {
    VoString name = vo_string_literal(key);
    return (ProbeMapEntry *)vo_map_at(map, &name);
}

typedef struct {
    VoMapEntry header;
    VoString key;
    VoWeakEntry *value;
} ProbeWeakMapEntry;

static int same_weak_key(const VoMapEntry *entry, const void *key) {
    return vo_string_equal(((const ProbeWeakMapEntry *)entry)->key, *(const VoString *)key);
}

static void drop_weak_map_entry(VoMapEntry *entry) {
    ProbeWeakMapEntry *item = (ProbeWeakMapEntry *)entry;
    vo_string_release(&item->key);
    vo_weak_entry_drop(&item->value);
}

static void probe_weak_map_expiration(void) {
    const VoMapType type = {sizeof(ProbeWeakMapEntry), colliding_hash, same_weak_key, drop_weak_map_entry};
    const VoTypeInfo target_type = {sizeof(VoObject)};
    const size_t offset = offsetof(ProbeWeakMapEntry, value);
    VoOwner map_owner, list_owner, target_owner;
    VoValueMap *map = vo_map_new_owner(&map_owner, &type);
    VoEmbeddedList *list = vo_list_new_stored(&list_owner, sizeof(VoWeakEntry *), vo_weak_entry_drop);
    VoObject *target = vo_new_owner(&target_owner, &target_type);
    VoWeakControl *staged = vo_weak_from_owner(target);
    CHECK(vo_list_add_weak(list, &staged) == VO_EMBED_OK && !staged);

    const char *keys[] = {"one", "two", "three", "four"};
    for (size_t i = 0; i < 4; ++i) {
        ProbeWeakMapEntry item = {0};
        vo_string_append(&item.key, vo_string_literal(keys[i]));
        staged = vo_weak_from_owner(target);
        CHECK(vo_map_put_weak(map, &item.key, &item.header, 1, offset, &staged) == VO_EMBED_OK && !staged);
    }
    CHECK(map->count == 4 && map->capacity == 8 && target->weak_block->weak_count == 5);
    ProbeWeakMapEntry fifth = {0};
    vo_string_append(&fifth.key, vo_string_literal("five"));
    staged = vo_weak_from_owner(target);
    size_t before = live_count;
    for (unsigned failure = 1; failure <= 3; ++failure) {
        fail_at = attempts + failure;
        CHECK(vo_map_put_weak(map, &fifth.key, &fifth.header, 1, offset, &staged) == VO_EMBED_NO_MEMORY);
        CHECK(staged && staged->weak_count == 6 && live_count == before);
        CHECK(map->count == 4 && map->capacity == 8 && !vo_map_at(map, &fifth.key));
    }
    fail_at = 0;
    CHECK(vo_map_put_weak(map, &fifth.key, &fifth.header, 1, offset, &staged) == VO_EMBED_OK && !staged);
    CHECK(map->count == 5 && map->capacity == 16 && target->weak_block->weak_count == 6);
    before = live_count;
    vo_release_owner();
    /* One object, one control block, and all six collection registrations are gone. */
    CHECK(live_count == before - 8 && map->count == 5 && list->count == 1);
    CHECK(!vo_list_read_weak(list, 0));
    for (size_t i = 0; i < map->count; ++i) {
        ProbeWeakMapEntry *entry = (ProbeWeakMapEntry *)vo_map_ordered(map)[i];
        CHECK(!entry->value && vo_map_at(map, &entry->key) == &entry->header);
    }
    CHECK(vo_map_remove_expired(map, offset) == 5 && !map->count && live_count == 4);
    vo_release_owner();
    vo_release_owner();
    CHECK(live_count == 0 && !vo_owners);
}

typedef struct {
    VoObject header;
    VoObject *child;
    VoString label;
} ProbeOwnedValue;

static void drop_owned_value(VoObject *object) {
    vo_string_release(&((ProbeOwnedValue *)object)->label);
}

static ProbeOwnedValue *stage_owned_value(VoOwner *owner) {
    static const VoTypeInfo leaf_type = {sizeof(VoObject)};
    static const VoTypeInfo value_type = {sizeof(ProbeOwnedValue), drop_owned_value};
    ProbeOwnedValue *value = vo_new_owner(owner, &value_type);
    vo_string_append(&value->label, vo_string_literal("owned buffer"));
    CHECK(vo_embedded_create(&value->header, &value->child, &leaf_type) == VO_EMBED_OK);
    return value;
}

static void probe_embedded_map_rollback(void) {
    const VoMapType type = {sizeof(ProbeMapEntry), colliding_hash, same_key, drop_entry};
    VoOwner map_owner, staged_owner;
    VoValueMap *map = vo_map_new_owner(&map_owner, &type);
    const char *keys[] = {"one", "two", "three", "four"};
    for (size_t i = 0; i < 4; ++i) {
        ProbeMapEntry entry = {0};
        entry.key = vo_string_literal(keys[i]);
        ProbeOwnedValue *child = stage_owned_value(&staged_owner);
        CHECK(vo_map_put_embedded(map, &entry.key, &entry.header, &child->header, 0) == VO_EMBED_OK);
        vo_disarm_owner(&staged_owner);
    }
    VoObject *original = find_entry(map, "one")->header.owned;
    VoWeakControl *old = vo_weak_from_owner(original);
    VoWeakControl *old_child = vo_weak_from_owner(((ProbeOwnedValue *)original)->child);
    ProbeMapEntry fifth = {0};
    fifth.key = vo_string_literal("five");
    ProbeOwnedValue *child = stage_owned_value(&staged_owner);
    VoMapEntry **storage = map->table;
    size_t before = live_count;
    for (unsigned failure = 1; failure <= 2; ++failure) {
        fail_at = attempts + failure;
        CHECK(vo_map_put_embedded(map, &fifth.key, &fifth.header, &child->header, 0) == VO_EMBED_NO_MEMORY);
        CHECK(map->table == storage && map->count == 4 && map->capacity == 8);
        CHECK(vo_owners == &staged_owner && live_count == before && !find_entry(map, "five"));
        CHECK(find_entry(map, "one")->header.owned == original && vo_weak_target(old) == original);
    }
    fail_at = 0;
    CHECK(vo_map_put_embedded(map, &fifth.key, &fifth.header, &child->header, 0) == VO_EMBED_OK);
    vo_disarm_owner(&staged_owner);
    CHECK(map->capacity == 16 && vo_weak_target(old) == original);

    ProbeMapEntry replacement = {0};
    replacement.key = vo_string_literal("one");
    child = stage_owned_value(&staged_owner);
    before = live_count;
    CHECK(vo_map_put_embedded(map, &replacement.key, &replacement.header, &child->header, 1) == VO_EMBED_OK);
    vo_disarm_owner(&staged_owner);
    CHECK(live_count == before - 3 && !vo_weak_target(old) && !vo_weak_target(old_child));
    CHECK(vo_map_ordered(map)[0]->owned == &child->header && map->count == 5);
    vo_weak_release(old);
    vo_weak_release(old_child);
    vo_release_owner();
    CHECK(live_count == 0 && !vo_owners);
}

static int probe_value_map(void) {
    const VoMapType type = {sizeof(ProbeMapEntry), colliding_hash, same_key, drop_entry};
    VoOwner owner;
    VoValueMap *map = vo_map_new_owner(&owner, &type);
    const char *keys[] = {"alpha", "beta", "gamma", "delta"};
    for (size_t i = 0; i < 4; ++i)
        put_entry(map, keys[i], keys[i]);
    CHECK(map->count == 4 && map->capacity == 8);

    ProbeMapEntry candidate = staged_entry("epsilon", "fifth");
    VoMapEntry **original = map->table;
    size_t before = live_count;
    for (unsigned step = 1; step <= 2; ++step) {
        fail_at = attempts + step;
        CHECK(vo_map_put(map, &candidate.key, &candidate.header, 1) == VO_EMBED_NO_MEMORY);
        CHECK(map->table == original && map->count == 4 && map->used == 4 && map->capacity == 8);
        CHECK(live_count == before && !find_entry(map, "epsilon"));
        for (size_t i = 0; i < 4; ++i) {
            ProbeMapEntry *item = find_entry(map, keys[i]);
            CHECK(item && &item->header == vo_map_ordered(map)[i]);
            CHECK(vo_string_equal(item->value, vo_string_literal(keys[i])));
        }
    }
    fail_at = 0;
    CHECK(vo_map_put(map, &candidate.key, &candidate.header, 1) == VO_EMBED_OK);
    CHECK(map->count == 5 && map->capacity == 16);

    VoString alpha = vo_string_literal("alpha");
    before = live_count;
    CHECK(vo_map_remove(map, &alpha) && live_count == before - 3);
    CHECK(!find_entry(map, "alpha") && find_entry(map, "beta") && find_entry(map, "epsilon"));
    CHECK(vo_string_equal(((ProbeMapEntry *)vo_map_ordered(map)[0])->key, vo_string_literal("beta")));
    put_entry(map, "alpha", "at end");
    CHECK(vo_string_equal(((ProbeMapEntry *)vo_map_ordered(map)[4])->value, vo_string_literal("at end")));
    ProbeMapEntry *old_beta = find_entry(map, "beta");
    put_entry(map, "beta", "updated");
    CHECK(find_entry(map, "beta") == old_beta);
    CHECK(vo_string_equal(old_beta->value, vo_string_literal("updated")));
    CHECK(vo_map_ordered(map)[0] == &old_beta->header);

    for (unsigned i = 0; i < 64; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "cycled%u", i);
        put_entry(map, name, "temporary");
        VoString key = vo_string_literal(name);
        CHECK(vo_map_remove(map, &key));
    }
    CHECK(map->count == 5 && map->capacity == 16);
    vo_map_clear(map);
    CHECK(!map->count && !map->table && live_count == 1);
    vo_release_owner();
    CHECK(live_count == 0 && !vo_owners);
    probe_weak_map_expiration();
    probe_embedded_map_rollback();
    return 0;
}

#undef CHECK
