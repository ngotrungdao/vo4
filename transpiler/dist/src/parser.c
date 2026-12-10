#include "compiler_internal.h"
#include <string.h>

static int take(Parser *p, const char *text) {
    if (!equal(p->token.text, text))
        return 0;
    advance(p);
    return 1;
}

static void require(Parser *p, const char *text) {
    if (!take(p, text))
        fail("expected '%s', got '%s'", text, p->token.text);
}

static Token parse_name(Parser *p, int primitive) {
    Token token = p->token;
    const char *name = token.text;
    if (token.kind != NAME || type_of(name) || equal(name, "x") ||
        equal(name, "return") || equal(name, "true") || equal(name, "false") ||
        equal(name, "null") || equal(name, "if") || equal(name, "else") ||
        equal(name, "while") || equal(name, "for") || equal(name, "in") ||
        equal(name, "break") || equal(name, "continue") ||
        equal(name, "class") || equal(name, "new") || equal(name, "List") || equal(name, "Map") ||
        equal(name, "this") || equal(name, "constructor") || equal(name, "extends") ||
        equal(name, "super") || equal(name, "protected") || equal(name, "virtual") ||
        equal(name, "override") || equal(name, "abstract") || equal(name, "interface") ||
        equal(name, "implements") || equal(name, "struct") || equal(name, "required") ||
        equal(name, "module") || equal(name, "import") || equal(name, "public") || equal(name, "as"))
        fail("expected an identifier, got '%s'", name);
    if (primitive) {
        if (*name == '_')
            name++;
        if (strncmp(name, "v_", 2) || !name[2])
            fail("value name '%s' requires v_ or _v_", token.text);
    }
    advance(p);
    return token;
}

static Token parse_named_type(Parser *p) {
    Token name = parse_name(p, 0);
    if (take(p, ".")) {
        Module *module = imported_module(p->unit, name.text);
        if (!module) {
            locate(name);
            fail("module '%s' is not imported in this file", name.text);
        }
        name = parse_name(p, 0);
        name.qualified = module;
    } else {
        name.qualified = selective_module(p->unit, name.text);
    }
    return name;
}

static Type parse_type(Parser *p) {
    Type type = type_of(p->token.text);
    if (type) {
        advance(p);
    } else {
        Token name = parse_named_type(p);
        type = intern_struct(name)->type;
    }
    if (take(p, "?")) {
        type = nullable_type(type);
        if (!type)
            fail("only supported primitive and string types can be marked nullable");
    }
    return type;
}

static Token parse_object_type(Parser *p, int *list_type) {
    *list_type = LIST_NONE;
    Token declaration = p->token;
    if (take(p, "Map")) {
        require(p, "<");
        Type key = parse_type(p);
        require(p, ",");
        Token referent = {0};
        Type value;
        if (take(p, "weak")) {
            referent = parse_named_type(p);
            value = WEAK;
        } else if (take(p, "embed")) {
            referent = parse_named_type(p);
            value = EMBEDDED;
        } else {
            value = parse_type(p);
        }
        require(p, ">");
        if (value == VOID)
            fail("map values cannot have type void");
        *list_type = intern_map_type(declaration, key, value, referent);
        return declaration;
    }
    if (!take(p, "List"))
        return parse_named_type(p);
    require(p, "<");
    Token element = p->token;
    if (take(p, "embed")) {
        *list_type = LIST_EMBED;
        element = parse_named_type(p);
    } else if (take(p, "weak")) {
        *list_type = LIST_WEAK;
        element = parse_named_type(p);
    } else {
        Type value_type = parse_type(p);
        if (value_type == VOID)
            fail("list elements cannot have type void");
        *list_type = LIST_VALUE_BASE + value_type;
    }
    require(p, ">");
    return element;
}

static void parse_arguments(Parser *p, Expression *call, int depth) {
    Expression **tail = &call->arguments;
    if (!take(p, ")")) {
        for (;;) {
            Parser named = *p;
            const char *label = NULL;
            if (named.token.kind == NAME) {
                const char *name = named.token.text;
                advance(&named);
                if (equal(named.token.text, ":"))
                    label = name;
                locate(p->token);
            }
            *tail = parse_expression(p, 1, depth + 1);
            if (label) {
                (*tail)->argument_label = label;
                (*tail)->named_source = named.rest;
                (*tail)->named_line = named.token.line;
            }
            tail = &(*tail)->next;
            if (take(p, ")"))
                break;
            require(p, ",");
            if (take(p, ")"))
                break;
        }
    }
}

static int precedence(const char *operator) {
    if (equal(operator, "??"))
        return 1;
    if (equal(operator, "||"))
        return 2;
    if (equal(operator, "&&"))
        return 3;
    if (equal(operator, "==") || equal(operator, "!="))
        return 4;
    if (operator[0] == '<' || operator[0] == '>')
        return 5;
    if (equal(operator, "+") || equal(operator, "-"))
        return 6;
    if (equal(operator, "x") || equal(operator, ":") || equal(operator, "%"))
        return 7;
    return 0;
}

Expression *parse_expression(Parser *p, int minimum, int depth) {
    Expression *expression = allocate(sizeof(*expression));
    if (depth > 256)
        fail("expression nesting limit exceeded");
    expression->token = p->token;
    if (take(p, "-")) {
        expression->kind = NEGATE;
        expression->left = parse_expression(p, 8, depth + 1);
    } else if (take(p, "new")) {
        expression->kind = NEW_OBJECT;
        expression->token = parse_object_type(p, &expression->list_type);
        require(p, "(");
        parse_arguments(p, expression, depth);
    } else if (take(p, "(")) {
        expression = parse_expression(p, 1, depth + 1);
        require(p, ")");
    } else if (p->token.kind == NUMBER || p->token.kind == STRING ||
               p->token.kind == TEMPLATE || equal(p->token.text, "true") ||
               equal(p->token.text, "false") || equal(p->token.text, "null")) {
        expression->kind = LITERAL;
        advance(p);
    } else {
        if (!take(p, "this"))
            expression->token = parse_name(p, 0);
        expression->kind = VARIABLE;
        if (take(p, "(")) {
            expression->kind = CALL;
            expression->token.qualified = selective_module(p->unit, expression->token.text);
            parse_arguments(p, expression, depth);
        }
    }
    for (int count = 0; equal(p->token.text, ".") || equal(p->token.text, "?.") ||
                        equal(p->token.text, "["); count++) {
        Expression *field = allocate(sizeof(*field));
        if (count == 256)
            fail("field access nesting limit exceeded");
        field->kind = FIELD;
        field->left = expression;
        field->token = p->token;
        field->weak_access = take(p, "?.");
        if (take(p, "[")) {
            field->kind = INDEX;
            field->right = parse_expression(p, 1, depth + 1);
            require(p, "]");
        } else {
            if (!field->weak_access)
                require(p, ".");
            field->token = parse_name(p, 0);
            if (take(p, "(")) {
                field->kind = METHOD;
                parse_arguments(p, field, depth);
                if (!field->weak_access && expression->kind == VARIABLE) {
                    Module *module = imported_module(expression->token.unit, expression->token.text);
                    if (module) {
                        field->kind = CALL;
                        field->token.qualified = module;
                        field->left = NULL;
                    }
                }
            }
        }
        expression = field;
    }
    for (int count = 0; precedence(p->token.text) >= minimum; count++) {
        Expression *binary;
        int level = precedence(p->token.text);
        if (count == 256)
            fail("expression chain limit exceeded");
        binary = allocate(sizeof(*binary));
        binary->kind = BINARY;
        binary->token = p->token;
        binary->left = expression;
        advance(p);
        binary->right = parse_expression(p, level + !equal(binary->token.text, "??"), depth + 1);
        expression = binary;
    }
    return expression;
}

static Statement *parse_block(Parser *p, int depth);

static int starts_owner(Parser *p) {
    Parser lookahead = *p;
    if (p->token.kind != NAME)
        return 0;
    if (equal(p->token.text, "List") || equal(p->token.text, "Map"))
        return 1;
    advance(&lookahead);
    if (take(&lookahead, ".")) {
        if (lookahead.token.kind != NAME) {
            locate(p->token);
            return 0;
        }
        advance(&lookahead);
    }
    locate(p->token);
    return lookahead.token.kind == NAME;
}

static int has_prefix(const char *name, char prefix) {
    if (*name == '_')
        name++;
    return name[0] == prefix && name[1] == '_' && name[2];
}

static void parse_binding(Parser *p, Binding *binding, int allow_embedded) {
    if (type_of(p->token.text)) {
        binding->type = parse_type(p);
        binding->name = parse_name(p, 1).text;
    } else {
        binding->type = WEAK;
        binding->class_name = parse_object_type(p, &binding->list_type);
        binding->name = parse_name(p, 0).text;
        if (!binding->list_type && has_prefix(binding->name, 'v'))
            binding->type = intern_struct(binding->class_name)->type;
        else if (allow_embedded && has_prefix(binding->name, 'e'))
            binding->type = EMBEDDED;
        else if (!has_prefix(binding->name, 'w'))
            fail("object %s '%s' requires %s", allow_embedded ? "field" : "parameter",
                 binding->name, allow_embedded ? "w_ or e_" : "w_");
    }
}

static void parse_object_local(Parser *p, Statement *node) {
    const char *name;
    node->kind = OWN;
    node->class_name = parse_object_type(p, &node->list_type);
    node->token = parse_name(p, 0);
    name = node->token.text;
    if (!node->list_type && has_prefix(name, 'v')) {
        node->kind = DECLARE;
        node->type = intern_struct(node->class_name)->type;
        if (take(p, "="))
            node->value = parse_expression(p, 1, 0);
        return;
    }
    if (has_prefix(name, 'w')) {
        node->kind = OBSERVE;
        if (take(p, "="))
            node->value = parse_expression(p, 1, 0);
        return;
    }
    if (!has_prefix(name, 's'))
        fail("object local '%s' requires s_ or w_", name);
    require(p, "=");
    require(p, "new");
    node->constructor = parse_object_type(p, &node->list_constructor);
    require(p, "(");
    node->value = allocate(sizeof(*node->value));
    parse_arguments(p, node->value, 0);
}

static void parse_control(Parser *p, Statement *node, int depth) {
    if (depth > 256)
        fail("control-flow nesting limit exceeded");
    node->kind = take(p, "if") ? IF : WHILE;
    if (node->kind == WHILE)
        require(p, "while");
    require(p, "(");
    node->value = parse_expression(p, 1, 0);
    require(p, ")");
    node->body = parse_block(p, depth + 1);
    if (node->kind == IF && take(p, "else")) {
        if (equal(p->token.text, "if")) {
            node->alternative = allocate(sizeof(*node->alternative));
            node->alternative->token = p->token;
            parse_control(p, node->alternative, depth + 1);
        } else {
            node->alternative = parse_block(p, depth + 1);
        }
    }
}

static void parse_iteration_binding(Parser *p, Token *name, Type *type, Token *class_name) {
    Type item_type = type_of(p->token.text);
    Token type_name = p->token;
    if (item_type)
        advance(p);
    else
        type_name = parse_named_type(p);
    int optional = take(p, "?");
    *name = parse_name(p, 0);
    if (has_prefix(name->text, 'v')) {
        *type = item_type ? item_type : intern_struct(type_name)->type;
        if (optional && !(*type = nullable_type(*type)))
            fail("only supported primitive and string types can be marked nullable");
    } else {
        if (item_type || optional || !has_prefix(name->text, 'w'))
            fail("for-in element requires a matching v_ or w_ binding");
        *class_name = type_name;
    }
}

static Statement *parse_block(Parser *p, int depth) {
    Statement *body = NULL;
    Statement **statement = &body;
    if (depth > 256)
        fail("block nesting limit exceeded");
    require(p, "{");
    while (!take(p, "}")) {
        Statement *node = allocate(sizeof(*node));
        node->token = p->token;
        if (equal(p->token.text, "{")) {
            node->kind = BLOCK;
            node->body = parse_block(p, depth + 1);
        } else if (equal(p->token.text, "if") || equal(p->token.text, "while")) {
            parse_control(p, node, depth);
        } else if (take(p, "for")) {
            node->kind = FOR_IN;
            require(p, "(");
            parse_iteration_binding(p, &node->token, &node->type, &node->class_name);
            if (take(p, ","))
                parse_iteration_binding(p, &node->iteration_value, &node->iteration_type,
                                        &node->iteration_class);
            require(p, "in");
            node->value = parse_expression(p, 1, 0);
            require(p, ")");
            node->body = parse_block(p, depth + 1);
        } else if (take(p, "super")) {
            node->kind = SUPER;
            node->value = allocate(sizeof(*node->value));
            require(p, "(");
            parse_arguments(p, node->value, 0);
        } else if (take(p, "break")) {
            node->kind = BREAK;
        } else if (take(p, "continue")) {
            node->kind = CONTINUE;
        } else if (type_of(p->token.text)) {
            node->kind = DECLARE;
            node->type = parse_type(p);
            node->token = parse_name(p, 1);
            if (take(p, "="))
                node->value = parse_expression(p, 1, 0);
        } else if (take(p, "return")) {
            node->kind = RETURN;
            if (!equal(p->token.text, ";"))
                node->value = parse_expression(p, 1, 0);
        } else if (starts_owner(p)) {
            parse_object_local(p, node);
        } else {
            node->kind = INVOKE;
            node->value = parse_expression(p, 1, 0);
            if ((node->value->kind == VARIABLE || node->value->kind == FIELD ||
                 node->value->kind == INDEX) && take(p, "=")) {
                node->kind = ASSIGN;
                node->token = node->value->token;
                node->destination = node->value;
                node->value = parse_expression(p, 1, 0);
            }
        }
        if (node->kind != BLOCK && node->kind != IF && node->kind != WHILE && node->kind != FOR_IN)
            require(p, ";");
        *statement = node;
        statement = &node->next;
    }
    return body;
}

static Function *parse_function(Parser *p, Class *owner, int constructor, int abstract_method) {
    Function *function = allocate(sizeof(*function));
    Binding **parameter = &function->parameters;
    if (constructor) {
        function->type = VOID;
        function->name = p->token;
        require(p, "constructor");
    } else {
        function->type = parse_type(p);
        function->name = parse_name(p, 0);
    }
    function->owner = owner;
    require(p, "(");
    if (!take(p, ")")) {
        int named = 0;
        for (;;) {
            if (!named && take(p, "{")) {
                named = 1;
                if (equal(p->token.text, "}"))
                    fail("named parameter group must contain a parameter");
            }
            if (named)
                take(p, "required");
            *parameter = allocate(sizeof(**parameter));
            parse_binding(p, *parameter, 0);
            (*parameter)->named_parameter = named;
            parameter = &(*parameter)->next;
            if (named) {
                if (!take(p, "}")) {
                    require(p, ",");
                    if (!take(p, "}"))
                        continue;
                }
                take(p, ",");
                require(p, ")");
                break;
            }
            if (take(p, ")"))
                break;
            require(p, ",");
            if (take(p, ")"))
                break;
        }
    }
    function->abstract_method = abstract_method;
    if (abstract_method)
        require(p, ";");
    else
        function->body = parse_block(p, 0);
    return function;
}

static int starts_method(Parser *p) {
    Parser lookahead = *p;
    if (p->token.kind != NAME)
        return 0;
    advance(&lookahead);
    if (take(&lookahead, ".") && lookahead.token.kind == NAME)
        advance(&lookahead);
    take(&lookahead, "?");
    if (lookahead.token.kind == NAME)
        advance(&lookahead);
    locate(p->token);
    return equal(lookahead.token.text, "(");
}

static Class *parse_class(Parser *p, int abstract_class) {
    Class *class_type = allocate(sizeof(*class_type));
    Binding **tail = &class_type->fields;
    Function **method = &class_type->methods;
    class_type->name = parse_name(p, 0);
    class_type->abstract_class = abstract_class;
    if (take(p, "extends"))
        class_type->base_name = parse_named_type(p);
    if (take(p, "implements")) {
        InterfaceLink **tail_interface = &class_type->interfaces;
        do {
            *tail_interface = allocate(sizeof(**tail_interface));
            (*tail_interface)->name = parse_named_type(p);
            tail_interface = &(*tail_interface)->next;
        } while (take(p, ","));
    }
    require(p, "{");
    while (!take(p, "}")) {
        int protected_member = take(p, "protected");
        int abstract_method = take(p, "abstract");
        int virtual_method = !abstract_method && take(p, "virtual");
        int override_method = !virtual_method && take(p, "override");
        if (equal(p->token.text, "constructor")) {
            if (protected_member || virtual_method || override_method || abstract_method)
                fail("these modifiers apply to fields or ordinary methods");
            if (class_type->constructor)
                fail("duplicate constructor");
            class_type->constructor = parse_function(p, class_type, 1, 0);
            continue;
        }
        if (starts_method(p)) {
            *method = parse_function(p, class_type, 0, abstract_method);
            (*method)->protected_member = protected_member;
            (*method)->declares_virtual = virtual_method;
            (*method)->declares_override = override_method;
            method = &(*method)->next;
            continue;
        }
        if (virtual_method || override_method || abstract_method)
            fail("virtual, override and abstract require a method");
        Binding *field = allocate(sizeof(*field));
        parse_binding(p, field, 1);
        field->protected_member = protected_member;
        if (field->type == VOID)
            fail("field cannot have type void");
        require(p, ";");
        for (Binding *previous = class_type->fields; previous; previous = previous->next)
            if (equal(previous->name, field->name))
                fail("duplicate field '%s'", field->name);
        *tail = field;
        tail = &field->next;
    }
    return class_type;
}

static Class *parse_interface(Parser *p) {
    Class *interface_type = allocate(sizeof(*interface_type));
    Function **method = &interface_type->methods;
    interface_type->name = parse_name(p, 0);
    interface_type->interface_type = 1;
    require(p, "{");
    while (!take(p, "}")) {
        *method = parse_function(p, interface_type, 0, 1);
        method = &(*method)->next;
    }
    return interface_type;
}

static void parse_struct(Parser *p, int exported) {
    Token name = parse_name(p, 0);
    StructType *structure = intern_struct(name);
    Binding **tail = &structure->fields;
    Function **method = &structure->methods;
    if (structure->defined)
        fail("duplicate struct '%s'", name.text);
    structure->defined = 1;
    structure->exported = exported;
    structure->name = name;
    require_visible(name, exported);
    require(p, "{");
    while (!take(p, "}")) {
        if (equal(p->token.text, "constructor")) {
            if (structure->constructor)
                fail("duplicate constructor");
            structure->constructor = parse_function(p, NULL, 1, 0);
            structure->constructor->struct_owner = structure;
            continue;
        }
        if (starts_method(p)) {
            *method = parse_function(p, NULL, 0, 0);
            (*method)->struct_owner = structure;
            method = &(*method)->next;
            continue;
        }
        Binding *field = allocate(sizeof(*field));
        parse_binding(p, field, 1);
        for (Binding *previous = structure->fields; previous; previous = previous->next)
            if (equal(previous->name, field->name))
                fail("duplicate field '%s'", field->name);
        require(p, ";");
        *tail = field;
        tail = &field->next;
    }
}

static void check_import_binding(SourceUnit *unit, Token binding) {
    if (imported_module(unit, binding.text) || selective_module(unit, binding.text)) {
        locate(binding);
        fail("duplicate import binding '%s'", binding.text);
    }
}

static void parse_headers(Parser *p) {
    Token name = {NAME, "", 1, p->path, p->unit};
    if (take(p, "module")) {
        name = parse_name(p, 0);
        require(p, ";");
    }
    p->unit->module = module_named(name);
    while (take(p, "import")) {
        Token import_name = parse_name(p, 0);
        if (!name.text[0])
            fail("import requires a module declaration");
        if (equal(import_name.text, name.text))
            fail("module '%s' cannot import itself", name.text);
        ModuleImport *entry = allocate(sizeof(*entry));
        entry->name = import_name;
        entry->module = module_named(import_name);
        entry->next = p->unit->imports;
        p->unit->imports = entry;
        if (take(p, "{")) {
            ImportSelection **tail = &entry->selections;
            for (;;) {
                Token selection = parse_name(p, 0);
                check_import_binding(p->unit, selection);
                *tail = allocate(sizeof(**tail));
                (*tail)->name = selection;
                tail = &(*tail)->next;
                if (take(p, "}"))
                    break;
                require(p, ",");
                if (take(p, "}"))
                    break;
            }
        } else {
            Token qualifier = take(p, "as") ? parse_name(p, 0) : import_name;
            check_import_binding(p->unit, qualifier);
            entry->qualifier = qualifier.text;
        }
        require(p, ";");
    }
}

void parse_program(Parser *p) {
    Function **tail = &functions;
    Class **class_tail = &classes;
    while (*tail)
        tail = &(*tail)->next;
    while (*class_tail)
        class_tail = &(*class_tail)->next;
    advance(p);
    parse_headers(p);
    while (p->token.kind != END) {
        int exported = take(p, "public");
        if (take(p, "struct")) {
            parse_struct(p, exported);
            continue;
        }
        int abstract_class = take(p, "abstract");
        if (abstract_class || equal(p->token.text, "class")) {
            require(p, "class");
            *class_tail = parse_class(p, abstract_class);
            (*class_tail)->exported = exported;
            require_visible((*class_tail)->name, exported);
            class_tail = &(*class_tail)->next;
            continue;
        }
        if (take(p, "interface")) {
            *class_tail = parse_interface(p);
            (*class_tail)->exported = exported;
            require_visible((*class_tail)->name, exported);
            class_tail = &(*class_tail)->next;
            continue;
        }
        *tail = parse_function(p, NULL, 0, 0);
        (*tail)->exported = exported;
        require_visible((*tail)->name, exported);
        tail = &(*tail)->next;
    }
}
