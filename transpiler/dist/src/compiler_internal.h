#ifndef VO4_INTERNAL_H
#define VO4_INTERNAL_H

#include <stdio.h>

typedef enum { END, NAME, NUMBER, STRING, TEMPLATE, SYMBOL } Kind;
typedef struct Module Module;
typedef struct SourceUnit SourceUnit;
typedef struct {
    Kind kind;
    const char *text;
    int line;
    const char *path;
    SourceUnit *unit;
    Module *qualified;
} Token;
typedef struct ImportSelection {
    Token name;
    struct ImportSelection *next;
} ImportSelection;
typedef struct ModuleImport {
    Token name;
    Module *module;
    const char *qualifier;
    ImportSelection *selections;
    struct ModuleImport *next;
} ModuleImport;
struct Module {
    const char *name;
    Token first_use;
    int loaded, resolved;
    Module *next;
};
struct SourceUnit {
    const char *path;
    Module *module;
    ModuleImport *imports;
    SourceUnit *next;
};
typedef struct {
    const char *rest;
    Token token;
    int line;
    const char *path;
    SourceUnit *unit;
} Parser;
typedef enum {
    INVALID, VOID, INTEGER, FLOAT, FLOAT32, BOOL, TEXT,
    NULL_INTEGER, NULL_FLOAT, NULL_FLOAT32, NULL_BOOL, NULL_TEXT,
    OBJECT, WEAK, EMBEDDED, FIRST_STRUCT
} Type;
typedef struct {
    const char *name;
    const char *runtime;
    Type result;
    Type parameters[3];
} StringOperation;
enum { LIST_NONE, LIST_EMBED, LIST_WEAK, LIST_VALUE_BASE };
/* Managed type tags are zero for classes, positive for lists, and negative for maps. */
typedef struct MapType {
    int id;
    Type key, value;
    Token declaration;
    Token referent_name;
    struct Class *referent;
    struct MapType *next;
} MapType;
extern MapType *map_types;
int intern_map_type(Token declaration, Type key, Type value, Token referent);
MapType *map_type(int id);
int map_key_supported(Type type);
typedef enum { LITERAL, VARIABLE, CALL, NEGATE, BINARY, FIELD, NEW_OBJECT, INDEX, METHOD } ExpressionKind;
typedef struct Expression {
    ExpressionKind kind;
    Token token;
    struct Expression *left, *right, *arguments, *next;
    const char *argument_label;
    const char *named_source;
    int named_line;
    int weak_access;
    int list_type;
    int template_scanned;
} Expression;
typedef struct Binding {
    const char *name;
    Type type;
    struct Binding *next, *next_declared;
    struct Class *class_type;
    struct Class *declaring_class;
    Token class_name;
    int list_type;
    int protected_member;
    int named_parameter;
} Binding;
typedef struct StructType {
    Token name;
    Token external_use;
    Type type;
    int defined, ordered;
    int exported;
    Module *module;
    Binding *fields;
    struct Function *methods, *constructor;
    struct StructType *next;
    struct StructType *layout_next;
} StructType;
typedef struct InterfaceLink {
    Token name;
    struct Class *type;
    struct InterfaceLink *next;
} InterfaceLink;
typedef struct Class {
    Token name;
    Token base_name;
    struct Class *base;
    int ordered;
    int abstract_class, interface_type;
    int exported;
    InterfaceLink *interfaces;
    Binding *fields;
    struct Function *methods;
    struct Function *constructor;
    struct Class *next;
} Class;
typedef enum { DECLARE, ASSIGN, RETURN, INVOKE, IF, WHILE, FOR_IN, BREAK, CONTINUE, BLOCK, OWN, OBSERVE, SUPER } StatementKind;
typedef struct Statement {
    StatementKind kind;
    Token token;
    Type type;
    Expression *value;
    Expression *destination;
    Token class_name, constructor;
    Token iteration_value, iteration_class;
    Type iteration_type;
    int list_type, list_constructor;
    struct Statement *body, *alternative, *next;
} Statement;
typedef struct Function {
    Token name;
    Type type;
    Binding *parameters;
    Statement *body;
    Class *owner;
    StructType *struct_owner;
    int mutates_receiver;
    int protected_member;
    int declares_virtual;
    int declares_override;
    int abstract_method;
    int exported;
    struct Function *virtual_root;
    struct Function *next;
} Function;
typedef struct {
    const char *code;
    Type type;
    const char *present;
    int owned_text;
    int known_present;
} Value;

extern int line;
extern Function *functions;
extern Class *classes;
extern StructType *structs;
extern StructType *struct_layouts;
extern Binding *locals;
extern Class *current_class;
extern StructType *current_struct;
extern Module *entry_module;

void fail(const char *format, ...);
void locate(Token token);
void *allocate(size_t bytes);
int equal(const char *a, const char *b);
Module *module_named(Token name);
Module *imported_module(SourceUnit *unit, const char *name);
Module *selective_module(SourceUnit *unit, const char *name);
Module *token_module(Token token);
void require_visible(Token use, int exported);

int valid_utf8(const unsigned char *s);
void advance(Parser *p);
Expression *parse_expression(Parser *p, int minimum, int depth);
void parse_program(Parser *p);

Type type_of(const char *text);
const char *type_name(Type type);
StructType *find_struct(Token name);
StructType *struct_for_type(Type type);
StructType *intern_struct(Token name);
Type nullable_type(Type type);
Type base_value_type(Type type);
int has_nullable_storage(Type type);
Binding *find_local(const char *name);
void bind(const char *name, Type type);
void reset_bindings(void);
int comparison(const char *operator);
Function *find_function(Token name);
Function *find_function_call(Expression *call);
unsigned parameter_count(Function *function);
Function *find_method(Class *owner, const char *name);
Function *resolve_method(Expression *e, Binding *receiver);
Function *resolve_struct_method(Expression *e, StructType *structure);
Class *find_class(Token name);
Binding *resolve_field(Expression *e);
Class *require_class(Token name);
Class *reference_class(Token name, int list_type);
int is_subclass(Class *actual, Class *expected);
int implements_interface(Class *actual, Class *interface_type);
void require_concrete(Class *class_type);
Binding *object_binding(Expression *e);
Binding *resolve_list_receiver(Expression *e);
Type common_list_method(const char *name);
Type hint(Expression *e);
const StringOperation *string_operation(Token method);
int has_fractional_literal(Expression *e);
void validate_functions(int require_main);
void validate_selective_imports(SourceUnit *units);

void emit_program(FILE *destination);

#endif
