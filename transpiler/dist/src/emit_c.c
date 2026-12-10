#include "compiler_internal.h"
#include "runtime.h"
#include "object_runtime.h"
#include "embedded_runtime.h"
#include "string_runtime.h"
#include "unicode_case_data.h"
#include "unicode_case_runtime.h"
#include "map_runtime.h"
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static FILE *output;
static int temporary_id;
static Function *current_function;
/* Ordinary instance calls enter with a live receiver. Only track facts within this invocation. */
static int this_live;
static const char *const c_types[] = {
    "invalid", "void", "int64_t", "double", "float", "uint8_t", "VoString",
    "VoMaybeInt64", "VoMaybeFloat64", "VoMaybeFloat32", "VoMaybeBool", "VoMaybeString", "invalid",
    "VoWeakControl *", "VoObject *"
};

static const char *format(const char *pattern, ...) {
    va_list arguments;
    int length;
    char *buffer;
    va_start(arguments, pattern);
    length = vsnprintf(NULL, 0, pattern, arguments);
    va_end(arguments);
    if (length < 0)
        fail("could not format generated code");
    buffer = allocate((size_t)length + 1);
    va_start(arguments, pattern);
    vsnprintf(buffer, (size_t)length + 1, pattern, arguments);
    va_end(arguments);
    return buffer;
}

static const char *c_name(const char *prefix, const char *name) {
    const unsigned char *s = (const unsigned char *)name;
    static const char hex[] = "0123456789abcdef";
    size_t prefix_length = strlen(prefix);
    char *result = allocate(prefix_length + 2 * strlen(name) + 1);
    char *end = result + prefix_length;
    memcpy(result, prefix, prefix_length);
    while (*s) {
        *end++ = hex[*s >> 4];
        *end++ = hex[*s++ & 15];
    }
    return result;
}

static const char *c_symbol(const char *prefix, Token name) {
    Module *module = token_module(name);
    return c_name(prefix, module && module->name[0] ? format("%s.%s", module->name, name.text) : name.text);
}

static const char *c_type(Type type) {
    StructType *structure = struct_for_type(type);
    return structure ? c_symbol("vo_struct_", structure->name) : c_types[type];
}

static const char *list_storage_arguments(int list_type) {
    if (list_type == LIST_WEAK)
        return "sizeof(VoWeakEntry *), vo_weak_entry_drop";
    Type type = list_type - LIST_VALUE_BASE;
    const char *drop = type == TEXT ? "vo_list_drop_text" :
                       type == NULL_TEXT ? "vo_list_drop_maybe_text" : "NULL";
    return format("sizeof(%s), %s", c_type(type), drop);
}

static const char *reference_type_name(Class *class_type, int list_type) {
    if (list_type < 0) {
        MapType *type = map_type(list_type);
        const char *value = type->referent ?
                            format("%s %s", type->value == WEAK ? "weak" : "embed", type->referent_name.text) :
                            type_name(type->value);
        return format("Map<%s, %s>", type_name(type->key), value);
    }
    if (list_type >= LIST_VALUE_BASE)
        return format("List<%s>", type_name(list_type - LIST_VALUE_BASE));
    if (list_type)
        return format("List<%s %s>", list_type == LIST_WEAK ? "weak" : "embed", class_type->name.text);
    return class_type->name.text;
}

static Value temporary(Value value) {
    const char *name = format("vo_tmp_%d", ++temporary_id);
    fprintf(output, "    %s %s = %s;\n", c_type(value.type), name, value.code);
    return (Value){name, value.type, value.present, 0, value.known_present};
}

static int nullable(Value value) {
    return value.present && !value.known_present;
}

static Value lower(Expression *e, Type expected);
static Value expect(Expression *e, Type type);
static Value lower_template(Expression *e);
static const char *quoted_text(const char *start, const char *end);
static const char *struct_place(Expression *e);

static int is_struct_this(Expression *e) {
    return current_struct && e->kind == VARIABLE && equal(e->token.text, "this");
}

static int direct_struct_receiver(Function *function) {
    return function->mutates_receiver || function == function->struct_owner->constructor;
}

static const char *struct_this_code(void) {
    return direct_struct_receiver(current_function) ? "(*vo_struct_receiver)" : "vo_struct_receiver";
}

static const char *cleanup_mark(void) {
    const char *name = format("vo_mark_%d", ++temporary_id);
    fprintf(output, "    VoOwner *%s = vo_owners;\n", name);
    return name;
}

static void cleanup_to(const char *name) {
    fprintf(output, "    vo_cleanup_to(%s);\n", name);
}

static void track_text(const char *slot) {
    const char *entry = format("vo_cleanup_%d", ++temporary_id);
    fprintf(output, "    VoOwner %s;\n    vo_track_text(&%s, &%s);\n", entry, entry, slot);
}

static Value text_temporary(const char *code, const char *present) {
    Value value = temporary((Value){code, TEXT, present});
    track_text(value.code);
    value.owned_text = 1;
    return value;
}

static const char *take_text(Value value) {
    return value.owned_text ? format("vo_string_take(&%s)", value.code) : value.code;
}

static const char *text_slot(const char *slot, Type type) {
    return type == NULL_TEXT ? format("(%s).value", slot) : slot;
}

static const char *storage_code(Value value, Type type, int transfer) {
    const char *data = transfer && value.type == TEXT ? take_text(value) : value.code;
    if (!has_nullable_storage(type))
        return data;
    return format("(%s){%s, %s}", c_type(type), value.present ? value.present : "1", data);
}

static Value unpack_storage(Value storage, const char *guard) {
    if (!has_nullable_storage(storage.type))
        return (Value){storage.code, storage.type, guard};
    const char *present = format("(%s).present", storage.code);
    if (guard)
        present = format("(%s && %s)", guard, present);
    return (Value){format("(%s).value", storage.code), base_value_type(storage.type), present};
}

static const char *value_equality(Value left, Value right) {
    StructType *structure = struct_for_type(left.type);
    const char *same = structure ?
                       format("%s(%s, %s)", c_symbol("vo_struct_equal_", structure->name),
                              left.code, right.code) : left.type == TEXT ?
                       format("vo_string_equal(%s, %s)", left.code, right.code) :
                       format("(%s == %s)", left.code, right.code);
    if (!left.present && !right.present)
        return same;
    const char *left_present = left.present ? left.present : "1";
    const char *right_present = right.present ? right.present : "1";
    return format("((%s) == (%s) && (!(%s) || %s))",
                  left_present, right_present, left_present, same);
}

static Value read_storage(Type type, const char *code) {
    if (has_nullable_storage(type)) {
        Value data = unpack_storage(temporary((Value){code, type}), NULL);
        if (data.type == TEXT)
            return text_temporary(format("vo_string_copy(%s)", data.code), data.present);
        return data;
    }
    if (type == TEXT)
        return text_temporary(format("vo_string_copy(%s)", code), NULL);
    return (Value){code, type};
}

static Value owned_result(Value storage, const char *guard) {
    Value value = unpack_storage(storage, guard);
    if (value.type == TEXT) {
        track_text(value.code);
        value.owned_text = 1;
    }
    return value;
}

static const char *target_code(Value value) {
    return value.type == EMBEDDED ? value.code : format("vo_weak_target(%s)", value.code);
}

static const char *field_code(Expression *e, const char *receiver) {
    Binding *field = resolve_field(e);
    return format("((%s *)(%s))->%s", c_symbol("vo_class_", field->declaring_class->name),
                  receiver, c_name("vo_field_", e->token.text));
}

static Value lower_field(Expression *e) {
    Binding *field = resolve_field(e);
    const char *receiver;
    const char *result;
    if (!field->declaring_class) {
        Value parent = is_struct_this(e->left) ? (Value){struct_this_code(), current_struct->type} :
                       lower(e->left, INVALID);
        if (nullable(parent))
            fail("use a fallback before accessing a field of a nullable struct result");
        return read_storage(field->type, format("(%s).%s", parent.code,
                                                c_name("vo_field_", field->name)));
    }
    if (!e->weak_access) {
        result = field_code(e, c_name("vo_v_", e->left->token.text));
        return read_storage(field->type, result);
    }
    Value weak = lower(e->left, WEAK);
    receiver = format("vo_target_%d", ++temporary_id);
    fprintf(output, "    VoObject *%s = %s;\n", receiver, target_code(weak));
    result = field_code(e, receiver);
    if (field->type == WEAK || field->type == EMBEDDED)
        return (Value){format("(%s ? %s : NULL)", receiver, result), field->type};
    if (has_nullable_storage(field->type))
        return read_storage(field->type, format("(%s ? %s : (%s){0})", receiver, result,
                                                c_type(field->type)));
    Value present = temporary((Value){format("(%s != NULL)", receiver), BOOL});
    int known_present = this_live && e->left->kind == VARIABLE && equal(e->left->token.text, "this");
    Value value;
    if (field->type == TEXT)
        value = text_temporary(format("(%s ? vo_string_copy(%s) : (VoString){0})", receiver, result),
                               present.code);
    else {
        const char *zero = struct_for_type(field->type) ? format("(%s){0}", c_type(field->type)) : "0";
        value = (Value){format("(%s ? %s : %s)", receiver, result, zero), field->type, present.code};
    }
    value.known_present = known_present;
    return value;
}

static int is_null(Expression *e) {
    return e->kind == LITERAL && equal(e->token.text, "null");
}

static Binding *reference_source(Expression *e, Class *expected, int list_type) {
    Binding *source = object_binding(e);
    if (source->list_type != list_type)
        fail("weak reference requires a matching object or embedded-list type");
    if (list_type ? source->class_type != expected :
        !is_subclass(source->class_type, expected) &&
        !(expected->interface_type && implements_interface(source->class_type, expected)))
        fail("expected weak reference to '%s', got '%s'", expected->name.text,
             source->class_type->name.text);
    return source;
}

/* The returned expression produces one owned handle. Its caller must store or release it. */
static const char *acquire_weak(Expression *e, Class *expected, int list_type) {
    if (!e || is_null(e))
        return "NULL";
    Binding *source = reference_source(e, expected, list_type);
    if (source->type == OBJECT) {
        if (equal(source->name, "this"))
            fail("constructor 'this' cannot escape");
        return format("vo_weak_from_owner((VoObject *)%s)", c_name("vo_v_", e->token.text));
    }
    if (source->type == EMBEDDED)
        return format("vo_weak_from_owner(%s)", lower(e, EMBEDDED).code);
    return format("vo_weak_copy(%s)", lower(e, WEAK).code);
}

static void track_weak(const char *slot) {
    const char *entry = format("vo_cleanup_%d", ++temporary_id);
    fprintf(output, "    VoOwner %s;\n    vo_track_weak(&%s, &%s);\n", entry, entry, slot);
}

static const char *function_name(Function *function) {
    if (function->struct_owner)
        return format("%s_%s", c_symbol("vo_sm_", function->struct_owner->name),
                      c_name("method_", function->name.text));
    if (function->owner)
        return format("%s_%s", c_symbol("vo_m_", function->owner->name),
                      c_name("method_", function->name.text));
    return format("%s_%u", c_symbol("vo_f_", function->name), parameter_count(function));
}

static const char *dispatch_name(Function *root) {
    return format("vo_dispatch_%s", function_name(root));
}

static const char *lower_arguments(Expression *argument, Function *function, const char *arguments) {
    unsigned count = parameter_count(function);
    const char **values = allocate(count * sizeof(*values));
    Binding *positional = function->parameters;
    unsigned position = 0;
    int started_named = 0;
    for (; argument; argument = argument->next) {
        Binding *parameter = NULL;
        Expression *input = argument;
        unsigned index = 0;
        if (argument->argument_label) {
            for (Binding *candidate = function->parameters; candidate; candidate = candidate->next, ++index) {
                if (candidate->named_parameter && equal(candidate->name, argument->argument_label)) {
                    parameter = candidate;
                    started_named = 1;
                    break;
                }
            }
        }
        if (!parameter) {
            if (!started_named && positional && !positional->named_parameter) {
                parameter = positional;
                index = position++;
                positional = positional->next;
            } else if (argument->argument_label && (started_named || (positional && positional->named_parameter))) {
                locate(argument->token);
                fail("unknown named argument '%s' to '%s'", argument->argument_label, function->name.text);
            } else if (started_named || (positional && positional->named_parameter)) {
                locate(argument->token);
                fail("expected a named argument to '%s'", function->name.text);
            } else {
                locate(argument->token);
                fail("too many arguments to '%s'", function->name.text);
            }
        }
        if (values[index]) {
            locate(argument->token);
            fail("duplicate argument '%s' to '%s'", parameter->name, function->name.text);
        }
        if (parameter->named_parameter) {
            Parser named = {.rest = argument->named_source, .line = argument->named_line,
                            .path = argument->token.path, .unit = argument->token.unit};
            advance(&named);
            input = parse_expression(&named, 1, 0);
            if (!equal(named.token.text, ",") && !equal(named.token.text, ")"))
                fail("expected the end of the named argument");
        }
        Value value;
        if (parameter->type == WEAK) {
            const char *handle = acquire_weak(input, parameter->class_type,
                                              parameter->list_type);
            value = temporary((Value){handle, WEAK});
            track_weak(value.code);
        } else {
            Value expected = expect(input, parameter->type);
            value = temporary((Value){storage_code(expected, parameter->type, 0), parameter->type});
        }
        values[index] = value.code;
    }
    unsigned index = 0;
    for (Binding *parameter = function->parameters; parameter; parameter = parameter->next, ++index) {
        if (!values[index]) {
            if (parameter->named_parameter)
                fail("missing named argument '%s' to '%s'", parameter->name, function->name.text);
            fail("too few arguments to '%s'", function->name.text);
        }
        arguments = format("%s%s%s", arguments, *arguments ? ", " : "", values[index]);
    }
    return arguments;
}

static Value lower_struct_method(Expression *e, StructType *structure) {
    Function *method = resolve_struct_method(e, structure);
    if (is_struct_this(e->left) && current_function == current_struct->constructor)
        fail("constructor 'this' cannot call instance methods");
    const char *scope = cleanup_mark();
    const char *receiver;
    if (method->mutates_receiver) {
        const char *place = struct_place(e->left);
        receiver = format("vo_struct_address_%d", ++temporary_id);
        fprintf(output, "    %s *%s = &%s;\n", c_type(structure->type), receiver, place);
    } else {
        Value snapshot = is_struct_this(e->left) ? (Value){struct_this_code(), structure->type} :
                         expect(e->left, structure->type);
        receiver = temporary(snapshot).code;
    }
    const char *arguments = lower_arguments(e->arguments, method, receiver);
    const char *call = format("%s(%s)", function_name(method), arguments);
    if (method->type == VOID) {
        fprintf(output, "    %s;\n", call);
        cleanup_to(scope);
        return (Value){"(void)0", VOID};
    }
    Value result = temporary((Value){call, method->type});
    cleanup_to(scope);
    return owned_result(result, NULL);
}

static const char *constructor_arguments(Class *class_type, int list, Expression *argument) {
    if (!list && class_type->constructor)
        return lower_arguments(argument, class_type->constructor, "");
    if (argument)
        fail("this constructor expects no arguments");
    return "";
}

static void call_constructor(Class *class_type, const char *object, const char *arguments) {
    fprintf(output, "    %s(%s%s%s);\n", function_name(class_type->constructor), object,
            *arguments ? ", " : "", arguments);
}

static const char *stage_object(Class *class_type, const char **entry) {
    const char *type = c_symbol("vo_class_", class_type->name);
    const char *object = format("vo_constructed_%d", ++temporary_id);
    *entry = format("vo_staged_owner_%d", ++temporary_id);
    fprintf(output, "    VoOwner %s;\n    %s *%s = vo_new_owner(&%s, &%s_type);\n",
            *entry, type, object, *entry, type);
    return object;
}

static Value lower_method(Expression *e, Binding *receiver) {
    Function *method = resolve_method(e, receiver);
    const char *result = NULL, *present = NULL;
    if (method->type != VOID) {
        result = format("vo_method_result_%d", ++temporary_id);
        fprintf(output, "    %s %s = {0};\n", c_type(method->type), result);
        if (e->weak_access) {
            present = format("vo_method_present_%d", ++temporary_id);
            fprintf(output, "    uint8_t %s = 0;\n", present);
        }
    }
    const char *outer = cleanup_mark();
    const char *handle = acquire_weak(e->left, receiver->class_type, 0);
    Value held = temporary((Value){handle, WEAK});
    track_weak(held.code);
    if (e->weak_access)
        fprintf(output, "    if (vo_weak_target(%s)) {\n", held.code);
    const char *argument_scope = cleanup_mark();
    const char *arguments = lower_arguments(e->arguments, method, held.code);
    if (e->weak_access)
        fprintf(output, "    if (vo_weak_target(%s)) {\n", held.code);
    if (present)
        fprintf(output, "    %s = 1;\n", present);
    if (result)
        fprintf(output, "    %s = ", result);
    else
        fputs("    ", output);
    fprintf(output, "%s(%s);\n",
            method->virtual_root ? dispatch_name(method->virtual_root) : function_name(method),
            arguments);
    if (e->weak_access)
        fputs("    }\n", output);
    cleanup_to(argument_scope);
    if (e->weak_access)
        fputs("    }\n", output);
    cleanup_to(outer);
    this_live = 0;
    return owned_result((Value){result ? result : "(void)0", method->type}, present);
}

static const char *map_entry_type(MapType *type) {
    return format("vo_map_entry_%d", -type->id);
}

static void track_map_text(const char *slot, Type type) {
    if (base_value_type(type) == TEXT)
        track_text(text_slot(slot, type));
}

static void lower_map_embedded_store(MapType *map, Expression *creation, const char *receiver,
                                     const char *held, const char *staged, int replacing) {
    Class *class_type = map->referent;
    fprintf(output, "    vo_map_require(vo_map_check_embedded(%s, &%s.key, %d));\n",
            receiver, staged, replacing);
    const char *arguments = constructor_arguments(class_type, 0, creation->arguments);
    if (held)
        fprintf(output, "    %s = (VoValueMap *)vo_weak_target(%s);\n    if (%s) {\n", receiver, held, receiver);
    fprintf(output, "    vo_map_require(vo_map_check_embedded(%s, &%s.key, %d));\n",
            receiver, staged, replacing);
    const char *entry;
    const char *object = stage_object(class_type, &entry);
    if (class_type->constructor) {
        fprintf(output, "    %s->constructing = 1;\n", receiver);
        call_constructor(class_type, object, arguments);
        if (held)
            fprintf(output, "    %s = (VoValueMap *)vo_weak_target(%s);\n    if (%s) {\n", receiver, held, receiver);
        fprintf(output, "    %s->constructing = 0;\n", receiver);
    }
    fprintf(output, "    vo_map_require(vo_map_put_embedded(%s, &%s.key, &%s.header, (VoObject *)%s, %d));\n",
            receiver, staged, staged, object, replacing);
    fprintf(output, "    vo_disarm_owner(&%s);\n", entry);
    if (map->key == TEXT)
        fprintf(output, "    %s.key = (VoString){0};\n", staged);
    if (held) {
        if (class_type->constructor)
            fputs("    } else vo_release_owner();\n", output);
        fputs("    }\n", output);
    }
}

static Value lower_map_operation(Expression *e, Binding *binding, Expression *replacement) {
    MapType *map = map_type(binding->list_type);
    int indexed = e->kind == INDEX;
    int reading = indexed && !replacement;
    int inserting = !indexed && equal(e->token.text, "insert");
    int embedded = map->value == EMBEDDED;
    int replacing = !indexed && embedded && equal(e->token.text, "replace");
    int storing = inserting || replacing || replacement;
    int removing = !indexed && equal(e->token.text, "remove");
    int checking = !indexed && equal(e->token.text, "containsKey");
    int counting = !indexed && equal(e->token.text, "count");
    int empty = !indexed && equal(e->token.text, "isEmpty");
    int clearing = !indexed && equal(e->token.text, "clear");
    int pruning = !indexed && map->value == WEAK && equal(e->token.text, "removeExpired");
    Expression *key = indexed ? e->right : e->arguments;
    if (!indexed && !storing && !removing && !checking && !counting && !empty && !clearing && !pruning)
        fail("unknown map method '%s'", e->token.text);
    if (replacement && embedded)
        fail("embedded map elements require insert or replace with a constructor");
    if (!indexed) {
        unsigned count = 0;
        for (Expression *arg = key; arg; arg = arg->next) {
            if (arg->argument_label)
                fail("map methods use positional arguments");
            ++count;
        }
        unsigned expected = storing ? 2 : removing || checking ? 1 : 0;
        if (count != expected)
            fail("map method '%s' expects %u argument(s)", e->token.text, expected);
    }
    if (embedded && storing) {
        Expression *creation = key->next;
        if (creation->kind != NEW_OBJECT || creation->list_type ||
            require_class(creation->token) != map->referent)
            fail("embedded map %s expects a key and new %s(...)", e->token.text, map->referent->name.text);
        require_concrete(map->referent);
    }
    Type type = reading ? map->value : checking || removing || empty ? BOOL : counting || pruning ? INTEGER : VOID;
    const char *result = NULL, *present = NULL;
    if (type != VOID) {
        result = format("vo_map_result_%d", ++temporary_id);
        fprintf(output, "    %s %s = {0};\n", c_type(type), result);
        if (type == WEAK)
            track_weak(result);
        else
            track_map_text(result, type);
        if (type != WEAK && type != EMBEDDED && (reading || e->weak_access)) {
            present = format("vo_map_present_%d", ++temporary_id);
            fprintf(output, "    uint8_t %s = 0;\n", present);
        }
    }
    const char *scope = cleanup_mark();
    const char *held = NULL;
    const char *receiver = c_name("vo_v_", e->left->token.text);
    if (e->weak_access) {
        held = temporary((Value){acquire_weak(e->left, NULL, binding->list_type), WEAK}).code;
        track_weak(held);
        fprintf(output, "    if (vo_weak_target(%s)) {\n", held);
        receiver = format("vo_map_target_%d", ++temporary_id);
    }
    const char *key_scope = cleanup_mark();
    const char *entry_type = map_entry_type(map);
    const char *staged = NULL;
    if (key) {
        staged = format("vo_map_staged_%d", ++temporary_id);
        Value key_value = expect(key, map->key);
        fprintf(output, "    %s %s = {.key = %s};\n", entry_type, staged,
                storage_code(key_value, map->key, 1));
        track_map_text(format("%s.key", staged), map->key);
    }
    if (held) {
        fprintf(output, "    VoValueMap *%s = (VoValueMap *)vo_weak_target(%s);\n", receiver, held);
        fprintf(output, "    if (%s) {\n", receiver);
    }
    const char *match_scope = cleanup_mark();
    if (storing && embedded) {
        lower_map_embedded_store(map, key->next, receiver, held, staged, replacing);
    } else if (storing) {
        Expression *input = inserting ? key->next : replacement;
        const char *weak = NULL;
        const char *value_slot = format("%s.value", staged);
        if (map->value == WEAK) {
            weak = temporary((Value){acquire_weak(input, map->referent, LIST_NONE), WEAK}).code;
            track_weak(weak);
        } else {
            Value value = expect(input, map->value);
            fprintf(output, "    %s.value = %s;\n", staged, storage_code(value, map->value, 1));
            track_map_text(value_slot, map->value);
        }
        if (held)
            fprintf(output, "    %s = (VoValueMap *)vo_weak_target(%s);\n    if (%s) {\n", receiver, held, receiver);
        if (weak)
            fprintf(output, "    vo_map_require(vo_map_put_weak(%s, &%s.key, &%s.header, %d, offsetof(%s, value), &%s));\n",
                    receiver, staged, staged, inserting, entry_type, weak);
        else
            fprintf(output, "    vo_map_require(vo_map_put(%s, &%s.key, &%s.header, %d));\n",
                    receiver, staged, staged, inserting);
        if (map->key == TEXT)
            fprintf(output, "    %s.key = (VoString){0};\n", staged);
        if (base_value_type(map->value) == TEXT)
            fprintf(output, "    %s = (VoString){0};\n", text_slot(value_slot, map->value));
        if (held)
            fputs("    }\n", output);
    } else if (reading) {
        const char *found = format("vo_map_found_%d", ++temporary_id);
        fprintf(output, "    %s *%s = (%s *)vo_map_at(%s, &%s.key);\n    if (%s) {\n",
                entry_type, found, entry_type, receiver, staged, found);
        if (type == WEAK) {
            fprintf(output, "    if (%s->value) %s = vo_weak_copy(%s->value->block);\n", found, result, found);
        } else if (type == EMBEDDED) {
            fprintf(output, "    %s = %s->header.owned;\n", result, found);
        } else {
            const char *read_scope = cleanup_mark();
            Value copy = read_storage(type, format("%s->value", found));
            fprintf(output, "    %s = %s;\n    %s = 1;\n", result, storage_code(copy, type, 1), present);
            cleanup_to(read_scope);
        }
        fputs("    }\n", output);
    } else if (removing) {
        fprintf(output, "    %s = vo_map_remove(%s, &%s.key);\n", result, receiver, staged);
    } else if (checking) {
        fprintf(output, "    %s = vo_map_at(%s, &%s.key) != NULL;\n", result, receiver, staged);
    } else if (counting || empty) {
        fprintf(output, "    %s = %s%s->count;\n", result, counting ? "(int64_t)" : "!", receiver);
    } else if (pruning) {
        fprintf(output, "    %s = vo_map_remove_expired(%s, offsetof(%s, value));\n",
                result, receiver, entry_type);
    } else {
        fprintf(output, "    vo_map_clear(%s);\n", receiver);
    }
    if (present && !reading)
        fprintf(output, "    %s = 1;\n", present);
    cleanup_to(match_scope);
    if (held)
        fputs("    }\n", output);
    cleanup_to(key_scope);
    if (held)
        fputs("    }\n", output);
    cleanup_to(scope);
    if (embedded && (storing || removing || clearing))
        this_live = 0;
    Value value = unpack_storage((Value){result ? result : "(void)0", type}, present);
    value.owned_text = value.type == TEXT;
    return value;
}

static Value lower_stored_list(Expression *e, Binding *binding, Expression *replacement) {
    Type type = binding->list_type == LIST_WEAK ? WEAK : binding->list_type - LIST_VALUE_BASE;
    int reading = e->kind == INDEX && !replacement;
    int adding = e->kind == METHOD && equal(e->token.text, "add");
    int inserting = e->kind == METHOD && equal(e->token.text, "insertAt");
    int replacing = e->kind == METHOD && equal(e->token.text, "replaceAt");
    int removing = e->kind == METHOD && equal(e->token.text, "removeAt");
    int pruning = e->kind == METHOD && type == WEAK && equal(e->token.text, "removeExpired");
    int joining = e->kind == METHOD && equal(e->token.text, "join");
    int contains = e->kind == METHOD && equal(e->token.text, "contains");
    int last_index = e->kind == METHOD && equal(e->token.text, "lastIndexOf");
    int index_of = last_index || (e->kind == METHOD && equal(e->token.text, "indexOf"));
    int remove_match = e->kind == METHOD && equal(e->token.text, "remove");
    int remove_all = e->kind == METHOD && equal(e->token.text, "removeAll");
    int searching = contains || index_of || remove_match || remove_all;
    Expression *index = e->kind == INDEX ? e->right : removing || inserting || replacing ? e->arguments : NULL;
    Expression *input = adding ? e->arguments : replacement;
    if (!reading && !replacement && !adding && !removing && !pruning && !joining && !inserting && !replacing && !searching)
        fail("unknown list method '%s'", e->token.text);
    if ((adding || removing) && (!e->arguments || e->arguments->next))
        fail("'%s' expects one argument", e->token.text);
    if (pruning && e->arguments)
        fail("removeExpired expects no arguments");
    if (joining && (!e->arguments || e->arguments->next || e->arguments->argument_label))
        fail("join expects one positional string separator");
    if (searching && (!e->arguments || e->arguments->next || e->arguments->argument_label))
        fail("%s expects one positional search value", e->token.text);
    if (inserting || replacing) {
        if (!index || !index->next || index->next->next ||
            index->argument_label || index->next->argument_label)
            fail("%s expects an index and a value as positional arguments", e->token.text);
        input = index->next;
    }

    Type output_type = reading ? type : joining ? TEXT : contains || remove_match ? BOOL :
                       pruning || index_of || remove_all ? INTEGER : VOID;
    const char *result = NULL;
    const char *present = NULL;
    if (output_type != VOID) {
        result = format("vo_stored_result_%d", ++temporary_id);
        fprintf(output, "    %s %s = %s;\n", c_type(output_type), result, index_of ? "-1" : "{0}");
        if (output_type == WEAK)
            track_weak(result);
        else if (base_value_type(output_type) == TEXT)
            track_text(text_slot(result, output_type));
        if (e->weak_access && output_type != WEAK) {
            present = format("vo_stored_present_%d", ++temporary_id);
            fprintf(output, "    uint8_t %s = 0;\n", present);
        }
    }

    const char *scope = cleanup_mark();
    const char *list = c_name("vo_v_", e->left->token.text);
    const char *held = NULL;
    if (e->weak_access) {
        held = temporary((Value){acquire_weak(e->left, binding->class_type, binding->list_type), WEAK}).code;
        track_weak(held);
        fprintf(output, "    if (vo_weak_target(%s)) {\n", held);
        list = format("vo_stored_list_%d", ++temporary_id);
        fprintf(output, "    VoEmbeddedList *%s;\n", list);
    }
    const char *operands = cleanup_mark();
    const char *position = NULL;
    if (index) {
        Value offset = temporary(expect(index, INTEGER));
        if (held)
            fprintf(output, "    %s = (VoEmbeddedList *)vo_weak_target(%s);\n    if (%s) {\n", list, held, list);
        position = format("vo_position_%d", ++temporary_id);
        fprintf(output, "    size_t %s = vo_list_index(%s);\n", position, offset.code);
        if (replacement || replacing)
            fprintf(output, "    (void)vo_list_stored_at(%s, %s);\n", list, position);
        if (inserting)
            fprintf(output, "    if (%s > %s->count) vo_require_list(VO_EMBED_BOUNDS);\n", position, list);
    }
    if (input) {
        Value staged = type == WEAK ?
                       temporary((Value){acquire_weak(input, binding->class_type, LIST_NONE), WEAK}) :
                       temporary((Value){storage_code(expect(input, type), type, 1), type});
        if (type == WEAK)
            track_weak(staged.code);
        else if (base_value_type(type) == TEXT)
            track_text(text_slot(staged.code, type));
        if (held)
            fprintf(output, "    %s = (VoEmbeddedList *)vo_weak_target(%s);\n    if (%s) {\n", list, held, list);
        if (type == WEAK && inserting)
            fprintf(output, "    vo_require_list(vo_list_insert_weak(%s, %s, &%s));\n", list, position, staged.code);
        else if (type == WEAK && adding)
            fprintf(output, "    vo_require_list(vo_list_add_weak(%s, &%s));\n", list, staged.code);
        else if (type == WEAK)
            fprintf(output, "    vo_require_list(vo_list_set_weak(%s, %s, &%s));\n", list, position, staged.code);
        else if (inserting)
            fprintf(output, "    vo_require_list(vo_list_insert_stored(%s, %s, &%s));\n", list, position, staged.code);
        else if (adding)
            fprintf(output, "    vo_require_list(vo_list_add_stored(%s, &%s));\n", list, staged.code);
        else
            fprintf(output, "    vo_list_set_stored(%s, %s, &%s);\n", list, position, staged.code);
        if (base_value_type(type) == TEXT)
            fprintf(output, "    %s = (VoString){0};\n", text_slot(staged.code, type));
        if (held)
            fputs("    }\n", output);
    } else if (reading) {
        const char *slot = format("*(%s *)vo_list_stored_at(%s, %s)", c_type(type), list, position);
        if (type == WEAK)
            fprintf(output, "    %s = vo_weak_copy(vo_list_read_weak(%s, %s));\n", result, list, position);
        else if (base_value_type(type) == TEXT) {
            Value copy = read_storage(type, slot);
            fprintf(output, "    %s = %s;\n", result, storage_code(copy, type, 1));
        } else
            fprintf(output, "    %s = %s;\n", result, slot);
        if (present)
            fprintf(output, "    %s = 1;\n", present);
    } else if (removing) {
        fprintf(output, "    vo_require_list(vo_list_remove(%s, %s));\n", list, position);
    } else if (joining) {
        Value separator = temporary(expect(e->arguments, TEXT));
        if (held)
            fprintf(output, "    %s = (VoEmbeddedList *)vo_weak_target(%s);\n    if (%s) {\n", list, held, list);
        fprintf(output, "    vo_list_join(&%s, %s, %s);\n", result, list, separator.code);
        if (present)
            fprintf(output, "    %s = 1;\n    }\n", present);
    } else if (searching) {
        Value needle = temporary(expect(e->arguments, type));
        if (held)
            fprintf(output, "    %s = (VoEmbeddedList *)vo_weak_target(%s);\n    if (%s) {\n", list, held, list);
        const char *offset = format("vo_search_offset_%d", ++temporary_id);
        const char *i = last_index ? format("vo_search_index_%d", ++temporary_id) : offset;
        const char *kept = NULL;
        if (remove_all) {
            kept = format("vo_kept_%d", ++temporary_id);
            fprintf(output, "    size_t %s = 0;\n", kept);
        }
        fprintf(output, "    for (size_t %s = 0; %s < %s->count; ++%s) {\n", offset, offset, list, offset);
        if (last_index)
            fprintf(output, "    size_t %s = %s->count - 1 - %s;\n", i, list, offset);
        const char *slot = format("((const %s *)%s->storage)[%s]", c_type(type), list, i);
        Value item = unpack_storage(temporary((Value){slot, type}), NULL);
        const char *matches = value_equality(item, needle);
        if (remove_all) {
            fprintf(output, "    %s = vo_list_compact_slot(%s, %s, %s, %s);\n    }\n",
                    kept, list, i, kept, matches);
            fprintf(output, "    %s = vo_list_finish_compaction(%s, %s);\n", result, list, kept);
        } else {
            fprintf(output, "    if (%s) {\n", matches);
            if (remove_match)
                fprintf(output, "        vo_require_list(vo_list_remove(%s, %s));\n", list, i);
            fprintf(output, "        %s = %s;\n        break;\n    }\n    }\n",
                    result, index_of ? format("(int64_t)%s", i) : "1");
        }
        if (present)
            fprintf(output, "    %s = 1;\n    }\n", present);
    } else {
        if (held)
            fprintf(output, "    %s = (VoEmbeddedList *)vo_weak_target(%s);\n", list, held);
        fprintf(output, "    %s = vo_list_remove_expired(%s);\n", result, list);
        if (present)
            fprintf(output, "    %s = 1;\n", present);
    }
    if (index && held)
        cleanup_to(operands);
    if (index && held)
        fputs("    }\n", output);
    cleanup_to(operands);
    if (held)
        fputs("    }\n", output);
    cleanup_to(scope);
    if (!reading)
        this_live = 0;
    Value value = unpack_storage((Value){result ? result : "(void)0", output_type}, present);
    value.owned_text = value.type == TEXT;
    return value;
}

static Value lower_list_reserve(Expression *e, Binding *binding) {
    if (!e->arguments || e->arguments->next || e->arguments->argument_label)
        fail("reserve expects one positional capacity argument");
    const char *scope = cleanup_mark();
    const char *held = NULL;
    const char *list = c_name("vo_v_", e->left->token.text);
    if (e->weak_access) {
        held = temporary((Value){acquire_weak(e->left, binding->class_type, binding->list_type), WEAK}).code;
        track_weak(held);
        fprintf(output, "    if (vo_weak_target(%s)) {\n", held);
    }
    const char *argument_scope = cleanup_mark();
    Value capacity = temporary(expect(e->arguments, INTEGER));
    if (held) {
        list = format("vo_reserve_list_%d", ++temporary_id);
        fprintf(output, "    VoEmbeddedList *%s = (VoEmbeddedList *)vo_weak_target(%s);\n"
                        "    if (%s) ", list, held, list);
    }
    fprintf(output, "    vo_require_list(vo_list_reserve(%s, %s));\n", list, capacity.code);
    cleanup_to(argument_scope);
    if (held)
        fputs("    }\n", output);
    cleanup_to(scope);
    return (Value){"(void)0", VOID};
}

static Value lower_common_list_method(Expression *e, Binding *binding, Type result) {
    if (equal(e->token.text, "reserve"))
        return lower_list_reserve(e, binding);
    if (e->arguments)
        fail("list method '%s' expects no arguments", e->token.text);

    const char *list;
    const char *present = NULL;
    if (e->weak_access) {
        Value receiver = lower(e->left, WEAK);
        list = format("vo_common_list_%d", ++temporary_id);
        fprintf(output, "    VoEmbeddedList *%s = (VoEmbeddedList *)%s;\n", list, target_code(receiver));
        present = format("(%s != NULL)", list);
    } else {
        list = c_name("vo_v_", e->left->token.text);
    }
    if (result == VOID) {
        if (present)
            fprintf(output, "    if (%s) ", present);
        fprintf(output, "    vo_require_list(vo_list_clear(%s));\n", list);
        this_live = 0;
        return (Value){"(void)0", VOID};
    }
    const char *query = result == BOOL ? format("(%s->count == 0)", list) :
                        equal(e->token.text, "capacity") ? format("((int64_t)%s->capacity)", list) :
                        format("vo_list_count(%s)", list);
    return temporary((Value){present ? format("(%s ? %s : 0)", present, query) : query, result, present});
}

static Value lower_list_identity_search(Expression *e, Binding *binding) {
    Expression *argument = e->arguments;
    if (!argument || argument->next || argument->argument_label)
        fail("%s expects one positional search value", e->token.text);

    const char *position = format("vo_identity_position_%d", ++temporary_id);
    int remove_all = equal(e->token.text, "removeAll");
    fprintf(output, "    int64_t %s = %d;\n", position, remove_all ? 0 : -1);
    const char *scope = cleanup_mark();
    const char *list = c_name("vo_v_", e->left->token.text);
    const char *held = NULL, *present = NULL;
    if (e->weak_access) {
        present = format("vo_identity_present_%d", ++temporary_id);
        fprintf(output, "    uint8_t %s = 0;\n", present);
        held = temporary((Value){acquire_weak(e->left, binding->class_type, binding->list_type), WEAK}).code;
        track_weak(held);
        fprintf(output, "    if (vo_weak_target(%s)) {\n", held);
    }
    const char *argument_scope = cleanup_mark();
    const char *needle = "NULL";
    if (!is_null(argument)) {
        Binding *source = reference_source(argument, binding->class_type, LIST_NONE);
        needle = source->type == OBJECT ? format("(VoObject *)%s", c_name("vo_v_", argument->token.text)) :
                 target_code(lower(argument, WEAK));
    }
    if (held) {
        list = format("vo_identity_list_%d", ++temporary_id);
        fprintf(output, "    VoEmbeddedList *%s = (VoEmbeddedList *)vo_weak_target(%s);\n"
                        "    if (%s) {\n", list, held, list);
    }
    int remove_match = equal(e->token.text, "remove");
    if (remove_all)
        fprintf(output, "    %s = vo_list_remove_all_identity(%s, %s);\n", position, list, needle);
    else
        fprintf(output, "    %s = vo_list_identity_index(%s, %s, %d);\n",
                position, list, needle, equal(e->token.text, "lastIndexOf"));
    if (remove_match) {
        fprintf(output, "    if (%s >= 0) vo_require_list(vo_list_remove(%s, (size_t)%s));\n",
                position, list, position);
    }
    if (remove_match || remove_all)
        this_live = 0;
    if (held)
        fprintf(output, "    %s = 1;\n    }\n", present);
    cleanup_to(argument_scope);
    if (held)
        fputs("    }\n", output);
    cleanup_to(scope);
    if (remove_match || equal(e->token.text, "contains"))
        return (Value){format("(%s >= 0)", position), BOOL, present};
    return (Value){position, INTEGER, present};
}

static Value lower_list_operation(Expression *e) {
    Binding *binding = resolve_list_receiver(e);
    if (binding->list_type < 0)
        return lower_map_operation(e, binding, NULL);
    Type common = e->kind == METHOD ? common_list_method(e->token.text) : INVALID;
    if (common)
        return lower_common_list_method(e, binding, common);
    if (e->kind == METHOD && equal(e->token.text, "join") && binding->list_type != LIST_VALUE_BASE + TEXT)
        fail("join requires List<string>");
    if (e->kind == METHOD && binding->list_type < LIST_VALUE_BASE &&
        (equal(e->token.text, "contains") || equal(e->token.text, "indexOf") || equal(e->token.text, "lastIndexOf") ||
         equal(e->token.text, "remove") || equal(e->token.text, "removeAll")))
        return lower_list_identity_search(e, binding);
    if (binding->list_type >= LIST_WEAK)
        return lower_stored_list(e, binding, NULL);
    int indexing = e->kind == INDEX;
    int appending = !indexing && equal(e->token.text, "add");
    int replacing = !indexing && equal(e->token.text, "replaceAt");
    int indexed_creation = replacing || (!indexing && equal(e->token.text, "insertAt"));
    int removing = !indexing && equal(e->token.text, "removeAt");
    Expression *operand = indexing ? e->right : e->arguments;
    Expression *creation = operand;
    const char *list, *held = NULL, *index = NULL, *result = NULL;
    if (!indexing && !appending && !indexed_creation && !removing)
        fail("unknown list method '%s'", e->token.text);
    if (removing && (!operand || operand->next))
        fail("removeAt expects an index");
    if (indexed_creation) {
        if (!operand || operand->argument_label)
            fail("embedded list %s expects an index and new %s(...)", e->token.text, binding->class_type->name.text);
        creation = operand->next;
    }
    if (appending || indexed_creation) {
        if (!creation || creation->next || creation->argument_label ||
            creation->kind != NEW_OBJECT || creation->list_type)
            fail("embedded list %s expects %snew %s(...)", e->token.text,
                 indexed_creation ? "an index and " : "", binding->class_type->name.text);
        if (require_class(creation->token) != binding->class_type)
            fail("embedded list %s requires a constructor for '%s'", e->token.text, binding->class_type->name.text);
        require_concrete(binding->class_type);
    }
    if (indexing) {
        result = format("vo_item_%d", ++temporary_id);
        fprintf(output, "    VoObject *%s = NULL;\n", result);
    }
    if (e->weak_access) {
        const char *handle = acquire_weak(e->left, binding->class_type, LIST_EMBED);
        held = temporary((Value){handle, WEAK}).code;
        track_weak(held);
        fprintf(output, "    if (vo_weak_target(%s)) {\n", held);
    }
    const char *marks = cleanup_mark();
    const char *arguments = appending ? constructor_arguments(binding->class_type, 0, creation->arguments) : "";
    if (!appending)
        index = temporary(expect(operand, INTEGER)).code;
    if (held) {
        list = format("vo_list_%d", ++temporary_id);
        fprintf(output, "    VoEmbeddedList *%s = (VoEmbeddedList *)vo_weak_target(%s);\n", list, held);
        fprintf(output, "    if (%s) {\n", list);
    } else {
        list = c_name("vo_v_", e->left->token.text);
    }
    if (indexing)
        fprintf(output, "    %s = vo_list_at(%s, %s);\n", result, list, index);
    else if (appending || indexed_creation) {
        const char *argument_scope = NULL;
        const char *commit = replacing ? "vo_list_replace_embedded_prepared" :
                             indexed_creation ? "vo_list_insert_embedded_prepared" : "vo_list_append_prepared";
        if (indexed_creation) {
            const char *position = format("vo_change_position_%d", ++temporary_id);
            fprintf(output, "    size_t %s = vo_list_index(%s);\n", position, index);
            index = position;
            fprintf(output, "    vo_require_list(vo_list_check_embedded_change(%s, %s, %d));\n", list, index, replacing);
            argument_scope = cleanup_mark();
            arguments = constructor_arguments(binding->class_type, 0, creation->arguments);
            if (held)
                fprintf(output, "    %s = (VoEmbeddedList *)vo_weak_target(%s);\n    if (%s) {\n", list, held, list);
            fprintf(output, "    vo_require_list(vo_list_check_embedded_change(%s, %s, %d));\n", list, index, replacing);
        }
        if (binding->class_type->constructor) {
            fprintf(output, "    if (%s->active_iterators) vo_require_list(VO_EMBED_ITERATING);\n", list);
            const char *entry, *object = stage_object(binding->class_type, &entry);
            call_constructor(binding->class_type, object, arguments);
            if (held) {
                fprintf(output, "    %s = (VoEmbeddedList *)vo_weak_target(%s);\n", list, held);
                fprintf(output, "    if (%s) {\n", list);
            }
            fprintf(output, "    vo_require_list(%s(%s, %sNULL, (VoObject *)%s));\n",
                    commit, list, indexed_creation ? format("%s, ", index) : "", object);
            fprintf(output, "    vo_disarm_owner(&%s);\n", entry);
            if (held)
                fputs("    } else vo_release_owner();\n", output);
        } else if (indexed_creation) {
            fprintf(output, "    vo_require_list(%s(%s, %s, NULL, NULL));\n", commit, list, index);
        } else {
            fprintf(output, "    vo_require_list(vo_list_append(%s, NULL));\n", list);
        }
        if (argument_scope) {
            if (held)
                fputs("    }\n", output);
            cleanup_to(argument_scope);
        }
    }
    else
        fprintf(output, "    vo_require_list(vo_list_remove(%s, vo_list_index(%s)));\n", list, index);
    if (held)
        fputs("    }\n", output);
    cleanup_to(marks);
    if (held)
        fputs("    }\n    vo_release_owner();\n", output);
    if (!indexing)
        this_live = 0;
    return indexing ? (Value){result, EMBEDDED} : (Value){"(void)0", VOID};
}

static Value expect(Expression *e, Type type) {
    Type base = base_value_type(type);
    if (has_nullable_storage(type) && is_null(e))
        return (Value){base == TEXT ? "(VoString){0}" : "0", base, "0"};
    Value value = lower(e, base);
    if (!has_nullable_storage(type) && nullable(value))
        fail("expected non-null %s, got nullable %s", type_name(type), type_name(value.type));
    if (value.type != base)
        fail("expected %s, got %s", type_name(type), type_name(value.type));
    return value;
}

static Value lower_struct_literal(Expression *e, StructType *structure) {
    Expression *argument = e->arguments;
    if (structure->constructor) {
        const char *scope = cleanup_mark();
        const char *slot = format("vo_constructed_value_%d", ++temporary_id);
        fprintf(output, "    %s %s = {0};\n", c_type(structure->type), slot);
        const char *args = lower_arguments(argument, structure->constructor, format("&%s", slot));
        fprintf(output, "    %s(%s);\n", function_name(structure->constructor), args);
        cleanup_to(scope);
        return (Value){slot, structure->type};
    }
    const char *values = "";
    for (Binding *field = structure->fields; field; field = field->next) {
        if (!argument)
            fail("too few fields for '%s(...)'", structure->name.text);
        Value value = expect(argument, field->type);
        Value stored = temporary((Value){storage_code(value, field->type, 0), field->type});
        values = format("%s%s%s", values, *values ? ", " : "", stored.code);
        argument = argument->next;
    }
    if (argument)
        fail("too many fields for '%s(...)'", structure->name.text);
    return (Value){format("(%s){%s}", c_type(structure->type), *values ? values : "0"),
                   structure->type};
}

static Value string_operand(Expression *e) {
    /* A call cannot change a plain local value binding. Borrow its bytes for the operation. */
    if (e->kind == VARIABLE) {
        Binding *local = find_local(e->token.text);
        if (local && local->type == TEXT)
            return (Value){c_name("vo_v_", local->name), TEXT};
    }
    return temporary(expect(e, TEXT));
}

static Value lower_string_method(Expression *e) {
    const StringOperation *operation = string_operation(e->token);
    if (e->weak_access)
        fail("string methods use '.' on a non-null string");
    unsigned count = 0;
    for (Expression *argument = e->arguments; argument; argument = argument->next) {
        if (argument->argument_label)
            fail("string methods use positional arguments");
        ++count;
    }
    unsigned arity = 0;
    while (arity < sizeof operation->parameters / sizeof operation->parameters[0] &&
           operation->parameters[arity])
        ++arity;
    if (count != arity)
        fail("string method '%s' expects %u argument(s)", operation->name, arity);

    const char *arguments = string_operand(e->left).code;
    unsigned index = 0;
    for (Expression *argument = e->arguments; argument; argument = argument->next) {
        Type type = operation->parameters[index++];
        Value value = type == TEXT ? string_operand(argument) : temporary(expect(argument, type));
        arguments = format("%s, %s", arguments, value.code);
    }
    if (operation->result == TEXT) {
        Value result = text_temporary("(VoString){0}", NULL);
        fprintf(output, "    %s(&%s, %s);\n", operation->runtime, result.code, arguments);
        return result;
    }
    return temporary((Value){format("%s(%s)", operation->runtime, arguments), operation->result});
}

static Value lower(Expression *e, Type expected) {
    const char *text = e->token.text;
    locate(e->token);
    switch (e->kind) {
    case INDEX:
        return lower_list_operation(e);
    case METHOD: {
        Type receiver_type = hint(e->left);
        if (receiver_type == TEXT)
            return lower_string_method(e);
        StructType *structure = struct_for_type(receiver_type);
        if (structure)
            return lower_struct_method(e, structure);
        Binding *receiver = object_binding(e->left);
        return receiver->list_type ? lower_list_operation(e) : lower_method(e, receiver);
    }
    case NEW_OBJECT:
        fail("new requires a strong local or embedded field destination");
        break;
    case FIELD:
        return lower_field(e);
    case LITERAL:
        if (is_null(e))
            return (Value){"NULL", WEAK};
        if (equal(text, "true") || equal(text, "false"))
            return (Value){equal(text, "true") ? "1" : "0", BOOL};
        if (e->token.kind == STRING)
            return (Value){format("vo_string_literal(%s)", quoted_text(text + 1, text + strlen(text) - 1)), TEXT};
        if (e->token.kind == TEMPLATE)
            return lower_template(e);
        errno = 0;
        if (expected == FLOAT32) {
            float number = strtof(text, NULL);
            if (errno == ERANGE)
                fail("float32 literal is out of range");
            return (Value){format("%.9ef", (double)number), FLOAT32};
        }
        if (expected == FLOAT || strpbrk(text, ".eE")) {
            double number = strtod(text, NULL);
            if (errno == ERANGE)
                fail("float64 literal is out of range");
            return (Value){format("%.17e", number), FLOAT};
        } else {
            long long number = strtoll(text, NULL, 10);
            if (errno == ERANGE)
                fail("int64 literal is out of range");
            return (Value){format("INT64_C(%lld)", number), INTEGER};
        }
    case VARIABLE: {
        Binding *local = find_local(text);
        if (!local)
            fail("unknown variable '%s'", text);
        if (is_struct_this(e))
            fail("struct 'this' cannot escape; use a field or method on it");
        if (local->type == OBJECT)
            fail("strong owner '%s' can only be used for field access", text);
        return read_storage(local->type, c_name("vo_v_", text));
    }
    case CALL: {
        StructType *structure = find_struct(e->token);
        if (structure) {
            require_visible(e->token, structure->exported);
            return lower_struct_literal(e, structure);
        }
        Function *function = find_function_call(e);
        if (equal(text, "main") || (!function && !find_function(e->token)))
            fail("unknown callable function '%s'", text);
        if (!function) {
            function = find_function(e->token);
            require_visible(e->token, function->exported);
        }
        const char *boundary = cleanup_mark();
        const char *arguments = lower_arguments(e->arguments, function, "");
        Value result = {format("%s(%s)", function_name(function), arguments), function->type};
        if (result.type == VOID) {
            fprintf(output, "    %s;\n", result.code);
            result.code = "(void)0";
        } else {
            result = temporary(result);
        }
        cleanup_to(boundary);
        this_live = 0;
        return owned_result(result, NULL);
    }
    case NEGATE:
    case BINARY: {
        Value left, right;
        if (equal(text, "??")) {
            left = lower(e->left, expected);
            if (!left.present)
                fail("'??' requires a nullable value on the left");
            Value result = left.type == TEXT ? text_temporary(take_text(left), NULL) :
                           temporary((Value){left.code, left.type});
            Value present = temporary((Value){left.present, BOOL});
            fprintf(output, "    if (!%s) {\n", left.present);
            const char *boundary = cleanup_mark();
            Type optional = nullable_type(left.type);
            right = expect(e->right, optional ? optional : left.type);
            if (left.type == TEXT)
                fprintf(output, "    vo_string_replace(&%s, %s);\n", result.code, take_text(right));
            else
                fprintf(output, "    %s = %s;\n", result.code, right.code);
            if (nullable(right)) {
                fprintf(output, "    %s = %s;\n", present.code, right.present);
                result.present = present.code;
            }
            cleanup_to(boundary);
            fputs("    }\n", output);
            return result;
        }
        if (equal(text, "&&") || equal(text, "||")) {
            Value result = temporary(expect(e->left, BOOL));
            fprintf(output, "    if (%s%s) {\n", *text == '|' ? "!" : "", result.code);
            const char *boundary = cleanup_mark();
            right = expect(e->right, BOOL);
            fprintf(output, "    %s = %s;\n", result.code, right.code);
            cleanup_to(boundary);
            fputs("    }\n", output);
            return result;
        }
        if (comparison(text)) {
            if ((equal(text, "==") || equal(text, "!=")) &&
                (is_null(e->left) || is_null(e->right))) {
                Value value = lower(is_null(e->left) ? e->right : e->left, INVALID);
                const char *present = value.present;
                if (value.type == WEAK || value.type == EMBEDDED)
                    present = format("(%s != NULL)", target_code(value));
                if (!present)
                    fail("null comparison requires a nullable value");
                return (Value){format("%s%s", *text == '=' ? "!" : "", present), BOOL};
            }
            Type operand = hint(e->left);
            if (!operand)
                operand = hint(e->right);
            if (!operand && has_fractional_literal(e))
                operand = FLOAT;
            left = lower(e->left, operand);
            Type optional = nullable_type(left.type);
            StructType *structure = struct_for_type(left.type);
            if ((optional || structure) && (equal(text, "==") || equal(text, "!="))) {
                left = temporary(left);
                if (structure) {
                    right = lower(e->right, left.type);
                    if (right.type != left.type)
                        fail("struct equality requires matching types '%s' and '%s'",
                             type_name(left.type), type_name(right.type));
                } else {
                    right = expect(e->right, optional);
                }
                right = temporary(right);
                return (Value){format("%s%s", *text == '!' ? "!" : "", value_equality(left, right)), BOOL};
            }
            if (nullable(left) || left.type == VOID || left.type == WEAK || left.type == EMBEDDED ||
                left.type == TEXT || structure ||
                (left.type == BOOL && (*text == '<' || *text == '>')))
                fail("operator '%s' cannot compare %s", text, type_name(left.type));
            left = temporary(left);
            right = expect(e->right, left.type);
            if (equal(text, "==") || equal(text, "!="))
                return (Value){format("%s%s", *text == '!' ? "!" : "", value_equality(left, right)), BOOL};
            return (Value){format("(%s %s %s)", left.code, text, right.code), BOOL};
        }
        if (equal(text, "+") && (hint(e->left) == TEXT || hint(e->right) == TEXT)) {
            left = string_operand(e->left);
            right = string_operand(e->right);
            Value result = text_temporary("(VoString){0}", NULL);
            fprintf(output, "    vo_string_append(&%s, %s);\n", result.code, left.code);
            fprintf(output, "    vo_string_append(&%s, %s);\n", result.code, right.code);
            return result;
        }
        Type inferred = hint(e);
        if (inferred)
            expected = inferred;
        else if (!expected && has_fractional_literal(e))
            expected = FLOAT;
        if (e->kind == NEGATE && expected != FLOAT && expected != FLOAT32 &&
            e->left->token.kind == NUMBER &&
            e->left->kind == LITERAL && equal(e->left->token.text, "9223372036854775808"))
            return (Value){"INT64_MIN", INTEGER};
        left = lower(e->left, expected);
        if (nullable(left) || (left.type != INTEGER && left.type != FLOAT && left.type != FLOAT32))
            fail("arithmetic requires numeric operands");
        if (e->kind == NEGATE)
            return (Value){format(left.type == INTEGER ? "vo_sub(0, %s)" : "(-%s)", left.code), left.type};
        left = temporary(left);
        right = expect(e->right, left.type);
        if (left.type == INTEGER) {
            const char *helper = *text == '+' ? "add" : *text == '-' ? "sub" :
                                 *text == 'x' ? "mul" : *text == ':' ? "div" : "mod";
            return (Value){format("vo_%s(%s, %s)", helper, left.code, right.code), INTEGER};
        }
        if (*text == '%')
            fail("modulo requires integer operands");
        return (Value){format("(%s %c %s)", left.code,
                             *text == 'x' ? '*' : *text == ':' ? '/' : *text, right.code), left.type};
    }
    }
    fail("invalid expression");
    return (Value){NULL, INVALID};
}

static const char *quoted_text(const char *begin, const char *end) {
    char *quoted = allocate((size_t)(end - begin) * 4 + 3);
    char *cursor = quoted;
    *cursor++ = '"';
    while (begin < end) {
        unsigned char byte = (unsigned char)*begin++;
        if (byte == '\\' && begin < end) {
            byte = (unsigned char)*begin++;
            switch (byte) {
            case 'n': byte = '\n'; break;
            case 'r': byte = '\r'; break;
            case 't': byte = '\t'; break;
            case '"': case '\\': case '$': case 96: break;
            default: fail("unsupported string escape");
            }
        }
        *cursor++ = '\\';
        *cursor++ = '0' + (byte >> 6);
        *cursor++ = '0' + ((byte >> 3) & 7);
        *cursor++ = '0' + (byte & 7);
    }
    *cursor++ = '"';
    *cursor = 0;
    return quoted;
}

typedef struct PrintPart {
    const char *start, *end;
    Value value;
    struct PrintPart *next;
} PrintPart;

static PrintPart **append_text(PrintPart **tail, const char *start, const char *end) {
    if (start == end)
        return tail;
    *tail = allocate(sizeof(**tail));
    (*tail)->start = start;
    (*tail)->end = end;
    return &(*tail)->next;
}

static PrintPart **prepare_print(PrintPart **tail, Expression *e, int depth) {
    const char *text = e->token.text;
    if (depth > 256)
        fail("interpolation nesting limit exceeded");
    if (e->kind == LITERAL && e->token.kind == STRING) {
        return append_text(tail, text + 1, text + strlen(text) - 1);
    } else if (e->kind == LITERAL && e->token.kind == TEMPLATE) {
        const char *cursor = text + 1, *start = cursor;
        const char *end = text + strlen(text) - 1;
        while (cursor < end) {
            if (*cursor == '\\' && cursor + 1 < end) {
                cursor += 2;
            } else if (cursor[0] == '$' && cursor[1] == '{') {
                Parser p = {.rest = cursor + 2, .line = e->token.line, .path = e->token.path, .unit = e->token.unit};
                Expression *embedded;
                tail = append_text(tail, start, cursor);
                advance(&p);
                embedded = parse_expression(&p, 1, 0);
                if (!equal(p.token.text, "}"))
                    fail("expected '}' after template expression");
                tail = prepare_print(tail, embedded, depth + 1);
                start = cursor = p.rest;
            } else {
                cursor++;
            }
        }
        return append_text(tail, start, end);
    } else {
        Value value = lower(e, INVALID);
        if (value.type == VOID || value.type == EMBEDDED || (value.type == WEAK && !is_null(e)))
            fail("cannot print %s", type_name(value.type));
        if (is_null(e)) {
            static const char null_text[] = "null";
            return append_text(tail, null_text, null_text + 4);
        }
        *tail = allocate(sizeof(**tail));
        (*tail)->value = value.type == TEXT ? value : temporary(value);
        return &(*tail)->next;
    }
}

static Value lower_template(Expression *e) {
    PrintPart *parts = NULL;
    Value result = text_temporary("(VoString){0}", NULL);
    prepare_print(&parts, e, 0);
    for (PrintPart *part = parts; part; part = part->next) {
        Value value = part->value;
        if (part->start) {
            fprintf(output, "    vo_string_append(&%s, vo_string_literal(%s));\n",
                    result.code, quoted_text(part->start, part->end));
            continue;
        }
        if (value.present)
            fprintf(output, "    if (!%s) vo_string_append(&%s, vo_string_literal(\"null\")); else {\n",
                    value.present, result.code);
        switch (value.type) {
        case TEXT: fprintf(output, "    vo_string_append(&%s, %s);\n", result.code, value.code); break;
        case INTEGER: fprintf(output, "    vo_string_append_int(&%s, %s);\n", result.code, value.code); break;
        case FLOAT: case FLOAT32:
            fprintf(output, "    vo_string_append_float(&%s, %s, %d);\n", result.code, value.code,
                    value.type == FLOAT32 ? 9 : 17);
            break;
        case BOOL: fprintf(output, "    vo_string_append(&%s, vo_string_literal((%s) ? \"true\" : \"false\"));\n",
                           result.code, value.code); break;
        default: fail("cannot interpolate %s", type_name(value.type));
        }
        if (value.present)
            fputs("    }\n", output);
    }
    return result;
}

static void print_expression(Expression *e) {
    PrintPart *parts = NULL;
    prepare_print(&parts, e, 0);
    for (PrintPart *part = parts; part; part = part->next) {
        Value value = part->value;
        if (part->start) {
            fprintf(output, "    vo_write(%s);\n", quoted_text(part->start, part->end));
            continue;
        }
        if (value.present)
            fprintf(output, "    if (!%s) vo_write(\"null\"); else {\n", value.present);
        switch (value.type) {
        case TEXT: fprintf(output, "    vo_write((%s).bytes ? (%s).bytes : \"\");\n", value.code, value.code); break;
        case INTEGER: fprintf(output, "    vo_print_int(%s);\n", value.code); break;
        case FLOAT: fprintf(output, "    vo_print_float(%s);\n", value.code); break;
        case FLOAT32: fprintf(output, "    vo_print_float32(%s);\n", value.code); break;
        case BOOL: fprintf(output, "    vo_write((%s) ? \"true\" : \"false\");\n", value.code); break;
        default: fail("cannot print %s", type_name(value.type));
        }
        if (value.present)
            fputs("    }\n", output);
    }
}

static int is_entry(Function *function) {
    return !function->owner && equal(function->name.text, "main");
}

static const char *parameter_name(Binding *parameter) {
    const char *prefix = parameter->type == WEAK || base_value_type(parameter->type) == TEXT ?
                         "vo_arg_" : "vo_v_";
    return c_name(prefix, parameter->name);
}

static void named_signature(Function *function, const char *name) {
    if (is_entry(function)) {
        fputs("int main(void)", output);
        return;
    }
    fprintf(output, "%s %s(", c_type(function->type), name);
    if (function->struct_owner) {
        fprintf(output, "%s %svo_struct_receiver",
                c_type(function->struct_owner->type), direct_struct_receiver(function) ? "*" : "");
        if (function->parameters)
            fputs(", ", output);
    } else if (function->owner) {
        if (function == function->owner->constructor)
            fprintf(output, "%s *vo_this_arg", c_symbol("vo_class_", function->owner->name));
        else
            fputs("VoWeakControl *vo_this_arg", output);
        if (function->parameters)
            fputs(", ", output);
    }
    else if (!function->parameters)
        fputs("void", output);
    for (Binding *parameter = function->parameters; parameter; parameter = parameter->next) {
        fprintf(output, "%s %s%s", c_type(parameter->type),
                parameter_name(parameter),
                parameter->next ? ", " : "");
    }
    fputc(')', output);
}

static void signature(Function *function) {
    named_signature(function, function_name(function));
}

static void emit_virtual_dispatch(Function *root) {
    const char *arguments = "vo_this_arg";
    for (Binding *parameter = root->parameters; parameter; parameter = parameter->next)
        arguments = format("%s, %s", arguments,
                           parameter_name(parameter));
    named_signature(root, dispatch_name(root));
    fputs(" {\n"
          "    VoObject *receiver = vo_weak_target(vo_this_arg);\n"
          "    if (!receiver) abort();\n"
          "    for (const VoTypeInfo *type = receiver->type; type; type = type->base_type) {\n", output);
    for (Class *class_type = classes; class_type; class_type = class_type->next) {
        Function *method = find_method(class_type, root->name.text);
        if (!method || method->abstract_method || class_type->interface_type)
            continue;
        if (root->owner->interface_type) {
            if (class_type->abstract_class || !implements_interface(class_type, root->owner))
                continue;
        } else if (method->owner != class_type || method->virtual_root != root) {
            continue;
        }
        fprintf(output, "        if (type == &%s_type) {\n",
                c_symbol("vo_class_", class_type->name));
        fprintf(output, "            %s%s(%s);\n",
                root->type == VOID ? "" : "return ", function_name(method), arguments);
        if (root->type == VOID)
            fputs("            return;\n", output);
        fputs("        }\n", output);
    }
    fputs("    }\n    abort();\n}\n\n", output);
}

static const char *struct_place(Expression *e) {
    if (is_struct_this(e)) {
        if (!direct_struct_receiver(current_function))
            fail("cannot mutate the receiver of a read-only struct method");
        return struct_this_code();
    }
    if (e->kind == VARIABLE)
        return c_name("vo_v_", e->token.text);
    if (e->kind != FIELD || e->weak_access)
        fail("struct field assignment requires a mutable local or a field reached without '?.'");
    if (resolve_field(e)->declaring_class)
        return field_code(e, c_name("vo_v_", e->left->token.text));
    return format("(%s).%s", struct_place(e->left), c_name("vo_field_", e->token.text));
}

static void emit_assignment(Statement *s) {
    Expression *destination = s->destination;
    Binding *binding;
    const char *slot;
    const char *held = NULL;
    const char *target = NULL;
    const char *strong_receiver = NULL;
    if (destination->kind == INDEX) {
        Binding *list = resolve_list_receiver(destination);
        if (list->list_type < 0) {
            lower_map_operation(destination, list, s->value);
            return;
        }
        if (list->list_type == LIST_EMBED)
            fail("embedded list elements cannot be assigned");
        lower_stored_list(destination, list, s->value);
        return;
    }
    if (destination->kind == FIELD) {
        binding = resolve_field(destination);
        if (!binding->declaring_class) {
            slot = struct_place(destination);
        } else if (destination->weak_access) {
            Binding *receiver = object_binding(destination->left);
            const char *handle = acquire_weak(destination->left, receiver->class_type,
                                              receiver->list_type);
            held = temporary((Value){handle, WEAK}).code;
            track_weak(held);
            fprintf(output, "    if (vo_weak_target(%s)) {\n", held);
            target = format("vo_target_%d", ++temporary_id);
            slot = field_code(destination, target);
        } else {
            const char *receiver = c_name("vo_v_", destination->left->token.text);
            strong_receiver = format("(VoObject *)%s", receiver);
            slot = field_code(destination, receiver);
        }
    } else {
        binding = find_local(s->token.text);
        if (!binding)
            fail("unknown variable '%s'", s->token.text);
        if (equal(binding->name, "this"))
            fail("cannot reassign 'this'");
        if (binding->type == OBJECT)
            fail("cannot reassign strong owner '%s'", s->token.text);
        slot = c_name("vo_v_", binding->name);
    }
    if (binding->type == EMBEDDED) {
        Expression *source = s->value;
        const char *boundary = cleanup_mark();
        Class *class_type = binding->class_type;
        if (!is_null(source) && (source->kind != NEW_OBJECT ||
            source->list_type != binding->list_type ||
            reference_class(source->token, source->list_type) != binding->class_type))
            fail("embedded field '%s' requires new %s() or null", binding->name,
                 reference_type_name(class_type, binding->list_type));
        const char *arguments = is_null(source) ? "" :
                                constructor_arguments(class_type, binding->list_type, source->arguments);
        if (!is_null(source) && !binding->list_type)
            require_concrete(class_type);
        if (held) {
            fprintf(output, "    VoObject *%s = vo_weak_target(%s);\n", target, held);
            fprintf(output, "    if (%s) {\n", target);
        }
        if (is_null(source)) {
            fprintf(output, "    vo_embedded_clear(&%s);\n", slot);
        } else if (!binding->list_type && class_type->constructor) {
            const char *entry, *object = stage_object(class_type, &entry);
            call_constructor(class_type, object, arguments);
            if (held) {
                fprintf(output, "    %s = vo_weak_target(%s);\n", target, held);
                fprintf(output, "    if (%s) {\n", target);
            }
            fprintf(output, "    vo_disarm_owner(&%s);\n", entry);
            fprintf(output, "    vo_commit_child(%s, &%s, (VoObject *)%s);\n",
                    held ? target : strong_receiver, slot, object);
            if (held)
                fputs("    } else vo_release_owner();\n", output);
        } else if (binding->list_type < 0) {
            fprintf(output, "    vo_map_require(vo_map_create_field(%s, &%s, &vo_map_type_%d));\n",
                    held ? target : strong_receiver, slot, -binding->list_type);
        } else if (binding->list_type >= LIST_WEAK) {
            fprintf(output, "    vo_require_list(vo_list_create_stored(%s, &%s, %s));\n",
                    held ? target : strong_receiver, slot, list_storage_arguments(binding->list_type));
        } else {
            fprintf(output, "    %s(%s(%s, &%s, &%s_type));\n",
                    binding->list_type ? "vo_require_list" : "vo_require_embedded",
                    binding->list_type ? "vo_list_create_field" : "vo_embedded_create",
                    held ? target : strong_receiver, slot,
                    c_symbol("vo_class_", binding->class_type->name));
        }
        if (held)
            fputs("    }\n", output);
        cleanup_to(boundary);
        if (held)
            fputs("    }\n    vo_release_owner();\n", output);
        this_live = 0;
        return;
    }
    const char *boundary = cleanup_mark();
    Value value;
    if (binding->type == WEAK)
        value = temporary((Value){acquire_weak(s->value, binding->class_type, binding->list_type), WEAK});
    else if (base_value_type(binding->type) == TEXT)
        value = expect(s->value, binding->type);
    else
        value = temporary(expect(s->value, binding->type));
    if (held) {
        fprintf(output, "    VoObject *%s = vo_weak_target(%s);\n", target, held);
        fprintf(output, "    if (%s) {\n", target);
    }
    if (binding->type == WEAK)
        fprintf(output, "    vo_weak_replace(&%s, %s);\n", slot, value.code);
    else if (base_value_type(binding->type) == TEXT) {
        fprintf(output, "    vo_string_replace(&%s, %s);\n", text_slot(slot, binding->type),
                take_text(value));
        if (binding->type == NULL_TEXT)
            fprintf(output, "    (%s).present = %s;\n", slot, value.present ? value.present : "1");
    }
    else
        fprintf(output, "    %s = %s;\n", slot, storage_code(value, binding->type, 1));
    if (held) {
        fputs("    }", output);
        if (binding->type == WEAK)
            fprintf(output, " else vo_weak_release(%s);", value.code);
        fputc('\n', output);
    }
    cleanup_to(boundary);
    if (held)
        fputs("    }\n    vo_release_owner();\n", output);
}

static void emit_iteration_value(const char *slot, Type type, const char *source) {
    Value copy = read_storage(type, source);
    fprintf(output, "    %s %s = %s;\n", c_type(type), slot, storage_code(copy, type, 1));
    track_map_text(slot, type);
}

static int lower_block(Function *function, Statement *body, const char *loop_boundary) {
    int returned = 0;
    int is_main = is_entry(function);
    Binding *outer = locals;
    const char *block_scope = cleanup_mark();
    for (Statement *s = body; s; s = s->next) {
        const char *name = s->token.text;
        locate(s->token);
        switch (s->kind) {
        case SUPER:
            fail("super(...) must be the first statement of a derived constructor");
            break;
        case BLOCK: {
            int block_returns;
            fputs("    {\n", output);
            block_returns = lower_block(function, s->body, loop_boundary);
            returned = returned || block_returns;
            fputs("    }\n", output);
            break;
        }
        case IF: {
            const char *boundary = cleanup_mark();
            Value condition = temporary(expect(s->value, BOOL));
            cleanup_to(boundary);
            int entry_live = this_live;
            int then_returns, else_returns = 0;
            fprintf(output, "    if (%s) {\n", condition.code);
            then_returns = lower_block(function, s->body, loop_boundary);
            int then_live = this_live;
            this_live = entry_live;
            if (s->alternative) {
                fputs("    } else {\n", output);
                else_returns = lower_block(function, s->alternative, loop_boundary);
            }
            if (!then_returns && !else_returns)
                this_live = then_live && this_live;
            else if (else_returns)
                this_live = then_live;
            fputs("    }\n", output);
            returned = returned || (then_returns && else_returns);
            break;
        }
        case WHILE: {
            Value condition;
            /* A later iteration can arrive after an invalidating operation in the body. */
            this_live = 0;
            fputs("    for (;;) {\n", output);
            const char *boundary = cleanup_mark();
            condition = temporary(expect(s->value, BOOL));
            cleanup_to(boundary);
            fprintf(output, "    if (!(%s)) break;\n", condition.code);
            lower_block(function, s->body, boundary);
            fputs("    }\n", output);
            break;
        }
        case FOR_IN: {
            Binding *source = object_binding(s->value);
            MapType *map = source->list_type < 0 ? map_type(source->list_type) : NULL;
            int paired = s->iteration_value.text != NULL;
            if (paired && !map)
                fail("key/value for-in requires a map");
            if (paired) {
                if (map->referent ? s->iteration_type || require_class(s->iteration_class) != map->referent :
                    s->iteration_type != map->value)
                    fail("for-in value binding must match the map value type");
            }
            Class *element = s->type ? NULL : require_class(s->class_name);
            if (map ? s->type != map->key :
                s->type ? source->list_type != LIST_VALUE_BASE + s->type :
                (source->list_type != LIST_WEAK && source->list_type != LIST_EMBED) ||
                source->class_type != element)
                fail("%s", map ? "for-in binding must match the map key type" :
                     "for-in binding must match the list element type");

            const char *handle = format("vo_iter_list_%d", ++temporary_id);
            const char *entry = format("vo_iter_cleanup_%d", ++temporary_id);
            const char *list = format("vo_iter_target_%d", ++temporary_id);
            const char *index = format("vo_iter_index_%d", ++temporary_id);
            const char *slot = c_name("vo_v_", name);
            fputs("    {\n", output);
            const char *scope = cleanup_mark();
            const char *initial = acquire_weak(s->value, element, source->list_type);
            fprintf(output, "    VoWeakControl *%s = %s;\n", handle, initial);
            cleanup_to(scope);
            fprintf(output, "    VoOwner %s;\n    %s(&%s, &%s);\n",
                    entry, map ? "vo_map_begin_iteration" : "vo_list_begin_iteration", entry, handle);
            const char *iteration_scope = cleanup_mark();
            fprintf(output, "    for (size_t %s = 0; ; ++%s) {\n", index, index);
            const char *collection = map ? "VoValueMap" : "VoEmbeddedList";
            fprintf(output, "    %s *%s = (%s *)vo_weak_target(%s);\n", collection, list, collection, handle);
            fprintf(output, "    if (!%s || %s >= %s->count) break;\n", list, index, list);
            Binding *before_element = locals;
            const char *map_entry = NULL;
            if (map) {
                map_entry = format("vo_iter_entry_%d", ++temporary_id);
                fprintf(output, "    %s *%s = (%s *)vo_map_ordered(%s)[%s];\n",
                        map_entry_type(map), map_entry, map_entry_type(map), list, index);
            }
            if (s->type) {
                const char *item = map ? format("%s->key", map_entry) :
                                         format("*(%s *)vo_list_stored_at(%s, %s)", c_type(s->type), list, index);
                emit_iteration_value(slot, s->type, item);
            } else {
                if (source->list_type == LIST_WEAK)
                    fprintf(output, "    VoWeakControl *%s = vo_weak_copy(vo_list_read_weak(%s, %s));\n",
                            slot, list, index);
                else
                    fprintf(output, "    VoWeakControl *%s = vo_weak_from_owner(%s->items[%s]);\n", slot, list, index);
                track_weak(slot);
            }
            bind(name, s->type ? s->type : WEAK);
            locals->class_type = element;
            if (paired) {
                const char *value_slot = c_name("vo_v_", s->iteration_value.text);
                locate(s->iteration_value);
                if (map->referent) {
                    if (map->value == WEAK)
                        fprintf(output, "    VoWeakControl *%s = %s->value ? vo_weak_copy(%s->value->block) : NULL;\n",
                                value_slot, map_entry, map_entry);
                    else
                        fprintf(output, "    VoWeakControl *%s = vo_weak_from_owner(%s->header.owned);\n",
                                value_slot, map_entry);
                    track_weak(value_slot);
                    bind(s->iteration_value.text, WEAK);
                    locals->class_type = map->referent;
                } else {
                    emit_iteration_value(value_slot, map->value, format("%s->value", map_entry));
                    bind(s->iteration_value.text, map->value);
                }
            }
            this_live = 0;
            lower_block(function, s->body, iteration_scope);
            locals = before_element;
            cleanup_to(iteration_scope);
            fputs("    }\n", output);
            cleanup_to(scope);
            fputs("    }\n", output);
            break;
        }
        case BREAK:
        case CONTINUE:
            if (!loop_boundary)
                fail("'%s' requires an enclosing loop", name);
            cleanup_to(loop_boundary);
            fprintf(output, "    %s;\n", name);
            break;
        case OWN: {
            Class *class_type = reference_class(s->class_name, s->list_type);
            const char *type_name;
            const char *owner_name;
            if (!s->list_type)
                require_concrete(class_type);
            if (s->list_constructor != s->list_type ||
                reference_class(s->constructor, s->list_constructor) != class_type)
                fail("constructor must match %s '%s'", s->list_type ? "list type" : "class",
                     reference_type_name(class_type, s->list_type));
            type_name = class_type ? c_symbol("vo_class_", class_type->name) : NULL;
            owner_name = c_name("vo_owner_", name);
            const char *boundary = cleanup_mark();
            const char *arguments = constructor_arguments(class_type, s->list_type,
                                                          s->value->arguments);
            bind(name, OBJECT);
            locals->class_type = class_type;
            locals->list_type = s->list_type;
            fprintf(output, "    VoOwner %s;\n", owner_name);
            if (s->list_type < 0)
                fprintf(output, "    VoValueMap *%s = vo_map_new_owner(&%s, &vo_map_type_%d);\n",
                        c_name("vo_v_", name), owner_name, -s->list_type);
            else if (s->list_type >= LIST_WEAK)
                fprintf(output, "    VoEmbeddedList *%s = vo_list_new_stored(&%s, %s);\n",
                        c_name("vo_v_", name), owner_name, list_storage_arguments(s->list_type));
            else
                fprintf(output, "    %s *%s = %s(&%s, &%s_type);\n",
                        s->list_type ? "VoEmbeddedList" : type_name, c_name("vo_v_", name),
                        s->list_type ? "vo_list_new_owner" : "vo_new_owner", owner_name, type_name);
            if (!s->list_type && class_type->constructor)
                call_constructor(class_type, c_name("vo_v_", name), arguments);
            if (!s->list_type && class_type->constructor)
                this_live = 0;
            fprintf(output, "    vo_disarm_owner(&%s);\n", owner_name);
            cleanup_to(boundary);
            fprintf(output, "    vo_track_owner(&%s, (VoObject *)%s);\n", owner_name, c_name("vo_v_", name));
            break;
        }
        case OBSERVE: {
            Class *class_type = reference_class(s->class_name, s->list_type);
            const char *slot = c_name("vo_v_", name);
            const char *boundary = cleanup_mark();
            const char *initial = acquire_weak(s->value, class_type, s->list_type);
            bind(name, WEAK);
            locals->class_type = class_type;
            locals->list_type = s->list_type;
            fprintf(output, "    VoWeakControl *%s = %s;\n", slot, initial);
            cleanup_to(boundary);
            track_weak(slot);
            break;
        }
        case DECLARE: {
            const char *slot = c_name("vo_v_", name);
            int owns_text = base_value_type(s->type) == TEXT;
            if (s->type == VOID)
                fail("variable '%s' cannot have type void", name);
            if (owns_text) {
                fprintf(output, "    %s %s = {0};\n", c_type(s->type), slot);
                track_text(text_slot(slot, s->type));
            }
            const char *boundary = cleanup_mark();
            if (owns_text) {
                if (s->value) {
                    Value text = expect(s->value, s->type);
                    fprintf(output, "    %s = %s;\n", slot, storage_code(text, s->type, 1));
                }
            } else {
                const char *initial = has_nullable_storage(s->type) || struct_for_type(s->type) ? "{0}" : "0";
                if (s->value)
                    initial = storage_code(expect(s->value, s->type), s->type, 1);
                fprintf(output, "    %s %s = %s;\n", c_type(s->type), slot, initial);
            }
            cleanup_to(boundary);
            bind(name, s->type);
            break;
        }
        case ASSIGN:
            emit_assignment(s);
            break;
        case RETURN:
            if (function->type == VOID && !s->value) {
                cleanup_to("vo_function_scope");
                fputs(is_main ? "    return 0;\n" : "    return;\n", output);
            } else if (function->type != VOID && s->value) {
                const char *boundary = cleanup_mark();
                Value value = expect(s->value, function->type);
                value = temporary((Value){storage_code(value, function->type, 1), function->type});
                cleanup_to(boundary);
                cleanup_to("vo_function_scope");
                fprintf(output, "    return %s;\n", value.code);
            } else {
                fail("return does not match %s", type_name(function->type));
            }
            returned = 1;
            break;
        case INVOKE: {
            const char *boundary = cleanup_mark();
            if (s->value->kind == METHOD) {
                lower(s->value, VOID);
                cleanup_to(boundary);
                break;
            }
            if (s->value->kind != CALL)
                fail("expected an assignment or function call");
            if (!s->value->token.qualified && equal(s->value->token.text, "print")) {
                Expression *argument = s->value->arguments;
                if (!argument || argument->next)
                    fail("print requires one argument");
                print_expression(argument);
                fputs("    vo_write(\"\\n\");\n", output);
            } else {
                Value value = lower(s->value, INVALID);
                fprintf(output, "    %s;\n", value.code);
            }
            cleanup_to(boundary);
            break;
        }
        }
    }
    if (!returned)
        cleanup_to(block_scope);
    locals = outer;
    return returned;
}

static void lower_function(Function *function) {
    int returned;
    int constructing = function->owner && function == function->owner->constructor;
    Statement *body = function->body;
    reset_bindings();
    current_class = function->owner;
    current_struct = function->struct_owner;
    current_function = function;
    this_live = function->owner && !constructing;
    signature(function);
    fputs(" {\n    VoOwner *vo_function_scope = vo_owners;\n", output);
    if (current_struct)
        bind("this", current_struct->type);
    if (function->owner && !constructing) {
        const char *slot = c_name("vo_v_", "this");
        bind("this", WEAK);
        locals->class_type = function->owner;
        fprintf(output, "    VoWeakControl *%s = vo_weak_copy(vo_this_arg);\n", slot);
        track_weak(slot);
    }
    for (Binding *parameter = function->parameters; parameter; parameter = parameter->next) {
        bind(parameter->name, parameter->type);
        locals->class_type = parameter->class_type;
        locals->list_type = parameter->list_type;
        if (parameter->type == WEAK) {
            const char *slot = c_name("vo_v_", parameter->name);
            fprintf(output, "    VoWeakControl *%s = vo_weak_copy(%s);\n", slot,
                    c_name("vo_arg_", parameter->name));
            track_weak(slot);
        } else if (base_value_type(parameter->type) == TEXT) {
            const char *slot = c_name("vo_v_", parameter->name);
            const char *payload = text_slot(slot, parameter->type);
            fprintf(output, "    %s %s = %s;\n", c_type(parameter->type), slot,
                    parameter_name(parameter));
            fprintf(output, "    %s = vo_string_copy(%s);\n", payload, payload);
            track_text(payload);
        }
    }
    if (constructing) {
        Class *base = function->owner->base;
        const char *slot = c_name("vo_v_", "this");
        if (base) {
            Expression *arguments = NULL;
            if (body && body->kind == SUPER) {
                locate(body->token);
                arguments = body->value->arguments;
                body = body->next;
            } else if (base->constructor && base->constructor->parameters) {
                fail("derived constructor must call super(...) with arguments");
            }
            const char *boundary = cleanup_mark();
            const char *values = constructor_arguments(base, 0, arguments);
            if (base->constructor)
                call_constructor(base, "&vo_this_arg->base", values);
            cleanup_to(boundary);
        }
        bind("this", OBJECT);
        locals->class_type = function->owner;
        fprintf(output, "    %s *%s = vo_this_arg;\n",
                c_symbol("vo_class_", function->owner->name), slot);
    }
    returned = lower_block(function, body, NULL);
    if (!returned && function->type != VOID)
        fail("function '%s' must return %s", function->name.text, type_name(function->type));
    if (!returned)
        cleanup_to("vo_function_scope");
    if (!returned && is_entry(function))
        fputs("    return 0;\n", output);
    fputs("}\n\n", output);
}

static const char *map_hash_code(Type type, const char *value, const char *seed) {
    StructType *structure = struct_for_type(type);
    if (structure)
        return format("%s(%s, %s)", c_symbol("vo_struct_hash_", structure->name), value, seed);
    return type == TEXT ? format("vo_map_hash_text(%s, %s)", seed, value) :
           format("vo_map_mix(%s, (uint64_t)(%s))", seed, value);
}

static void emit_struct(StructType *structure) {
    const char *name = c_type(structure->type);
    fprintf(output, "typedef struct %s {\n", name);
    if (!structure->fields)
        fputs("    uint8_t empty;\n", output);
    for (Binding *field = structure->fields; field; field = field->next)
        fprintf(output, "    %s %s;\n", c_type(field->type), c_name("vo_field_", field->name));
    fprintf(output, "} %s;\n", name);

    fprintf(output, "static int %s(%s left, %s right) {\n",
            c_symbol("vo_struct_equal_", structure->name), name, name);
    for (Binding *field = structure->fields; field; field = field->next) {
        const char *member = c_name("vo_field_", field->name);
        StructType *nested = struct_for_type(field->type);
        if (nested) {
            fprintf(output, "    if (!%s(left.%s, right.%s)) return 0;\n",
                    c_symbol("vo_struct_equal_", nested->name), member, member);
        } else if (has_nullable_storage(field->type)) {
            fprintf(output, "    if (left.%s.present != right.%s.present ||\n"
                            "        (left.%s.present && left.%s.value != right.%s.value)) return 0;\n",
                    member, member, member, member, member);
        } else {
            fprintf(output, "    if (left.%s != right.%s) return 0;\n", member, member);
        }
    }
    fputs("    return 1;\n}\n\n", output);
    if (map_types && map_key_supported(structure->type)) {
        fprintf(output, "static uint64_t %s(%s key, uint64_t seed) {\n",
                c_symbol("vo_struct_hash_", structure->name), name);
        for (Binding *field = structure->fields; field; field = field->next) {
            const char *member = format("key.%s", c_name("vo_field_", field->name));
            fprintf(output, "    seed = %s;\n", map_hash_code(field->type, member, "seed"));
        }
        fputs("    return seed;\n}\n\n", output);
    }
}

static void emit_map_type(MapType *type) {
    int id = -type->id;
    const char *entry = map_entry_type(type);
    const char *key = format("*(const %s *)key", c_type(type->key));
    fprintf(output, "typedef struct { VoMapEntry header; %s key; ", c_type(type->key));
    if (type->value != EMBEDDED)
        fprintf(output, "%s value; ", type->value == WEAK ? "VoWeakEntry *" : c_type(type->value));
    fprintf(output, "} %s;\n", entry);
    fprintf(output, "static uint64_t vo_map_hash_%d(const void *key, uint64_t seed) {\n"
                    "    return %s;\n}\n", id, map_hash_code(type->key, key, "seed"));
    Value left = {format("((const %s *)entry)->key", entry), type->key};
    Value right = {key, type->key};
    fprintf(output, "static int vo_map_equal_%d(const VoMapEntry *entry, const void *key) {\n"
                    "    return %s;\n}\n", id, value_equality(left, right));
    fprintf(output, "static void vo_map_drop_%d(VoMapEntry *entry) {\n", id);
    if (type->key == TEXT)
        fprintf(output, "    vo_string_release(&((%s *)entry)->key);\n", entry);
    if (type->value == WEAK)
        fprintf(output, "    vo_weak_entry_drop(&((%s *)entry)->value);\n", entry);
    if (base_value_type(type->value) == TEXT)
        fprintf(output, "    vo_string_release(&%s);\n", text_slot(format("((%s *)entry)->value", entry), type->value));
    fprintf(output, "}\nstatic const VoMapType vo_map_type_%d = {sizeof(%s), vo_map_hash_%d, vo_map_equal_%d, vo_map_drop_%d};\n\n",
            id, entry, id, id, id);
}

void emit_program(FILE *destination) {
    output = destination;
    temporary_id = 0;
    fputs(vo4_object_runtime, output);
    fputs(vo4_string_runtime, output);
    for (size_t i = 0; i < sizeof vo4_unicode_case_data / sizeof vo4_unicode_case_data[0]; ++i)
        fputs(vo4_unicode_case_data[i], output);
    fputs(vo4_unicode_case_runtime, output);
    for (Type type = NULL_INTEGER; type <= NULL_TEXT; type++)
        fprintf(output, "typedef struct { uint8_t present; %s value; } %s;\n",
                c_type(base_value_type(type)), c_type(type));
    fputc('\n', output);
    fputs(vo4_embedded_runtime, output);
    fputs(vo4_runtime, output);
    if (map_types)
        fputs(vo4_map_runtime, output);
    for (StructType *structure = struct_layouts; structure; structure = structure->layout_next)
        emit_struct(structure);
    for (MapType *type = map_types; type; type = type->next)
        emit_map_type(type);
    for (Class *class_type = classes; class_type; class_type = class_type->next) {
        if (class_type->interface_type)
            continue;
        const char *name = c_symbol("vo_class_", class_type->name);
        const char *release = "NULL";
        const char *base = class_type->base ? c_symbol("vo_class_", class_type->base->name) : NULL;
        fprintf(output, "typedef struct %s {\n", name);
        if (base)
            fprintf(output, "    %s base;\n", base);
        else
            fputs("    VoObject header;\n", output);
        for (Binding *field = class_type->fields; field; field = field->next)
            fprintf(output, "    %s %s;\n", c_type(field->type), c_name("vo_field_", field->name));
        fprintf(output, "} %s;\n", name);
        for (Binding *field = class_type->fields; field; field = field->next) {
            if (field->type != WEAK && base_value_type(field->type) != TEXT)
                continue;
            if (equal(release, "NULL")) {
                release = c_symbol("vo_release_fields_", class_type->name);
                fprintf(output, "static void %s(VoObject *header) {\n    %s *object = (%s *)header;\n",
                        release, name, name);
            }
            const char *slot = format("object->%s", c_name("vo_field_", field->name));
            if (field->type == WEAK)
                fprintf(output, "    vo_weak_release(%s);\n", slot);
            else
                fprintf(output, "    vo_string_release(&%s);\n", text_slot(slot, field->type));
        }
        if (!equal(release, "NULL"))
            fputs("}\n", output);
        fprintf(output, "static const VoTypeInfo %s_type = {sizeof(%s), %s, %s};\n\n",
                name, name, release, base ? format("&%s_type", base) : "NULL");
    }
    for (Function *function = functions; function; function = function->next) {
        signature(function);
        fputs(";\n", output);
    }
    for (StructType *structure = structs; structure; structure = structure->next) {
        if (structure->constructor) {
            signature(structure->constructor);
            fputs(";\n", output);
        }
        for (Function *method = structure->methods; method; method = method->next) {
            signature(method);
            fputs(";\n", output);
        }
    }
    for (Class *class_type = classes; class_type; class_type = class_type->next) {
        if (class_type->constructor) {
            signature(class_type->constructor);
            fputs(";\n", output);
        }
        for (Function *method = class_type->methods; method; method = method->next) {
            if (method->abstract_method)
                continue;
            signature(method);
            fputs(";\n", output);
        }
    }
    fputc('\n', output);
    for (Class *class_type = classes; class_type; class_type = class_type->next)
        for (Function *method = class_type->methods; method; method = method->next)
            if (method->virtual_root == method)
                emit_virtual_dispatch(method);
    for (Function *function = functions; function; function = function->next) {
        locate(function->name);
        lower_function(function);
    }
    for (StructType *structure = structs; structure; structure = structure->next) {
        if (structure->constructor) {
            locate(structure->constructor->name);
            lower_function(structure->constructor);
        }
        for (Function *method = structure->methods; method; method = method->next) {
            locate(method->name);
            lower_function(method);
        }
    }
    for (Class *class_type = classes; class_type; class_type = class_type->next) {
        if (class_type->constructor) {
            locate(class_type->constructor->name);
            lower_function(class_type->constructor);
        }
        for (Function *method = class_type->methods; method; method = method->next) {
            if (method->abstract_method)
                continue;
            locate(method->name);
            lower_function(method);
        }
    }
    current_class = NULL;
    current_struct = NULL;
    current_function = NULL;
    if (fflush(output) || ferror(output))
        fail("could not write generated C");
}
