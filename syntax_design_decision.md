# Syntax Design Decisions

This document records the syntax decisions confirmed so far for the language.

## Identifier rules

- Identifiers are case-sensitive.
- Unicode letters are allowed.
- Identifiers cannot begin with a digit.
- Digits are allowed after the first character.
- `_` is allowed inside identifiers to join words.
- A space separates identifiers. It does not join words into one identifier.
- These examples are legal identifiers:

```vo4
v_đôi_mắt
_private
số2
```

## Ownership and visibility prefixes

Ownership and visibility are encoded in the identifier prefix.

```text
s_ = strong
w_ = weak
e_ = embed
v_ = value
_  = private
```

Examples:

```text
s_con_chó   strong public
_s_con_chó  strong private

w_con_chó   weak public
_w_con_chó  weak private

e_con_chó   embed public
_e_con_chó  embed private
```

The prefix remains part of the identifier. The compiler uses it to determine ownership and visibility.

The standalone prefixes `s_`, `w_`, and `e_` are reserved and are not valid complete identifiers.

## Variable declarations

The confirmed declaration form is:

```vo4
int64 v_đôi_mắt = 23;
```

## Property and parameter prefixes

Every property and parameter name must carry a prefix. The declaration and its type determine which prefix is valid.

```text
s_ = strong
w_ = weak
e_ = embed
```

Examples:

```vo4
class ConChó {
    ConChó w_bạn;
    ConChó e_chó_con;
}
```

Value variables, properties, and parameters must use `v_`, or `_v_` where private visibility applies.

- Functions and methods pass values by value using `v_`. This prefix covers primitives, strings, enums, unmanaged structs, and ordinary noncapturing function references.
- Managed object properties use `w_` for weak references or `e_` for embedded children.
- Functions and methods accept managed object parameters as weak references using `w_`. Ownership stays with the existing owner, including the parent of an embedded child.
- Strong ownership (`s_`) is reserved for function-local declarations.

## Function declarations

The confirmed function form is:

```vo4
int64 trả_tiền_thối() {
}
```

## Operators

The currently confirmed operators are:

```text
+  -  x  :  %
```

`x` means multiplication.

`:` means division.

`%` means modulo.

Operator precedence and associativity follow the established rules used by C, C++, Java, and C#.

## String interpolation

Strings use JavaScript-style backtick templates with `${...}` interpolation:

```vo4
`こんにちは ${variable}`
```

The interpolation expression is enclosed by `${` and `}`.

## Comments

The samples currently use these comment forms:

```vo4
// single-line comment

/*
   multi-line comment
*/

/// documentation comment
```

The exact documentation-comment behavior remains to be specified.

## Sample program

```vo4
int64 v_đôi_mắt = 23;

int64 trả_tiền_thối() {
    return v_đôi_mắt;
}

`Có ${v_đôi_mắt} đôi mắt.`
```

## Statement terminators

Simple statements end with a required semicolon (`;`). This includes variable declarations, assignments, return statements, and standalone function calls. The closing brace of a function declaration ends the declaration.

## Primitive type names

- Boolean: `bool` (1 byte)
- Signed integers: `int8`, `int16`, `int32`, `int64`
- Unsigned integers: `uint8`, `uint16`, `uint32`, `uint64`
- Floating point: `float32`, `float64`
- Character: `char4` (a 4-byte Unicode scalar)

Numeric type suffixes give the width in bits. The suffix in `char4` gives the width in bytes. Use these explicit-width spellings in declarations.

## Literals

| Kind | Syntax |
| --- | --- |
| Boolean | Lowercase `true` and `false` |
| Null | Lowercase `null` where the type permits null |
| Character | Single quotes around exactly one Unicode scalar after escape processing, as in `'a'`, `'ế'`, and `'\n'`. The type is `char4`. |
| Integer | Decimal digits, as in `0`, `23`, and `1000` |
| Floating point | Decimal fractions and scientific notation, as in `3.14`, `1.0`, and `1e-3`. A decimal point requires digits on both sides. |

Character escapes are `\n`, `\r`, `\t`, `\\`, and `\'`. A leading minus is a unary operator, as in `-23`.

Numeric literals take their type from context when an expected numeric type is available. A literal outside that type's range is a compile-time error. Without an expected type, integer literals default to `int64` and floating-point literals default to `float64`.

Hexadecimal and binary literals, digit separators, and numeric suffixes are deferred.

## Control flow

`if` and `while` require a parenthesized `bool` condition and a braced body. An `if` can be followed by any number of `else if` clauses and an optional `else` block. A `while` checks its condition before each iteration.

`break;` exits the nearest enclosing loop. `continue;` starts its next condition check. Locals declared in a body are visible within that body and its nested blocks. Local names are unique within a function.

The supported comparisons are `==`, `!=`, `<`, `<=`, `>`, and `>=`. Numeric comparisons use matching operand types, with numeric literals typed by context. Boolean operands support equality and inequality. The operators `&&` and `||` require boolean operands and evaluate their right operand only when needed. From tightest to loosest, binary operators group as multiplication/division/modulo, addition/subtraction, ordering, equality, `&&`, and `||`.

```vo4
void main() {
    int64 v_số_bánh_kẹo = 50;
    int64 v_lượng_người = 33;

    if (v_lượng_người <= 0) {
        print("Cần ít nhất một người.");
    } else if (v_số_bánh_kẹo < v_lượng_người) {
        print("Mỗi người nhận tối đa một chiếc.");
    } else {
        int64 v_mỗi_người = v_số_bánh_kẹo : v_lượng_người;
        int64 v_còn_lại = v_số_bánh_kẹo % v_lượng_người;
        print(`Mỗi người nhận ${v_mỗi_người} chiếc, còn lại ${v_còn_lại} chiếc.`);
    }

    int64 v_i = 0;
    while (v_i < 5) {
        v_i = v_i + 1;
        if (v_i == 2) {
            continue;
        }
        if (v_i == 4) {
            break;
        }
        print(v_i);
    }
}
```

## Embedded class fields

An `s_` binding owns the root of an ownership tree and is declared only inside a function. Its binding is permanent and its scope controls the root's lifetime. An `e_` class field owns a child beneath that root. Fresh construction in the field gives the child one parent for its lifetime. Class fields that refer to existing objects use `w_`, which leaves ownership with the existing owner. A weak back-reference to a parent is valid and creates no ownership cycle.

An `e_` field holds one child object owned by its containing object. Use `_e_` for a private embedded field. The field starts empty. Assign `new ClassName()` to construct a child directly in the field or replace its current child. Assign `null` to clear the field. Replacement and clearing destroy the old subtree and invalidate its weak handles.

Use `?.` to access a child or copy the field into a `w_` variable to observe it. The containing object retains ownership. A failed replacement allocation leaves the previous child in the slot until the normal error cleanup runs.

```vo4
class Nút {
    int64 v_giá_trị;
    Nút e_con;
}

void main() {
    Nút s_gốc = new Nút();
    s_gốc.e_con = new Nút();
    s_gốc.e_con?.v_giá_trị = 7;
    Nút w_con = s_gốc.e_con;
    print(w_con?.v_giá_trị);
    s_gốc.e_con = null;
    print(w_con == null);
}
```

## Lists

Lists start empty. Create them with `new List<...>()` in an `s_` local or an `e_` field. A `w_` reference can observe an existing list.

| Element type | Example | Element behavior |
| --- | --- | --- |
| Value | `List<int64>`, `List<string?>`, `List<Point>` | Stores a copy of each value. Reads also copy the value. |
| Weak reference | `List<weak Person>` | Stores a weak handle to an existing object, or null. The target's owner controls its lifetime. |
| Embedded object | `List<embed Person>` | Creates and owns its elements directly. |

For value and weak-reference lists, use `add(value)` to append, `list[i]` to read, `list[i] = value;` to replace, and `removeAt(i)` to remove. Indices are zero-based and invalid indices on a live list raise a runtime error. Weak and embedded list references use `?.` for methods and `?.[i]` for reads and assignments. If the list is absent or expires before access, operations are skipped and reads yield null.

An expired weak entry reads as null and keeps its index. Use `removeExpired()` on a weak-reference list to remove null and expired entries, release their handles, and return the number removed. Replacement, removal, and list destruction also release stored handles. An object's destruction does not remove entries from any list.

### Embedded elements

`List<embed Nút>` is a list that owns its elements. Construct an empty list with `new List<embed Nút>()` in an `s_` local or an `e_` field. A `w_` binding can observe either list. Indices are zero-based `int64` values.

| Operation | Example | Ownership behavior |
| --- | --- | --- |
| Declare an embedded list field | `List<embed Nút> e_các_nút;` | The containing object owns the list, and the list owns its elements. |
| Append a child to a live list | `s_danh_sách.appendNew();` or `w_danh_sách?.appendNew();` | Creates a default-initialized element directly in the list. |
| Observe an element | `Nút w_nút = s_danh_sách[v_chỉ_số];` or `Nút w_nút = w_danh_sách?.[v_chỉ_số];` | Supplies a weak reference to the element. |
| Remove an element | `w_danh_sách?.removeAt(v_chỉ_số);` | Destroys the element and its subtree, invalidating their weak references. |

An embedded list field uses `?.` for its methods and index access, like a weak list reference. If the list is absent or expires while an argument is evaluated, indexing yields null and a method call is skipped. An out-of-bounds index on a live list raises a runtime error.

List growth preserves weak handles to existing elements. Removal shifts later elements down by one position and invalidates handles to the removed subtree. Destroying the list reclaims its remaining children.

### Iterating lists

```vo4
for (Nút w_nút in s_các_nút) {
    print(w_nút?.v_giá_trị ?? 0);
}
```

`for (T w_item in source)` works with `List<embed T>` and `List<weak T>`. Use `for (T v_item in source)` with `List<T>` to copy each value. The type must match the element type and the body must use braces. The source is evaluated once. Iteration follows index order. An empty or absent list runs no iterations. If the original list is destroyed or replaced during the body, iteration ends before the next element.

Each reference iteration creates a scoped weak binding. Expired weak entries are visited as null. A copy stored in another weak binding can outlive the loop and expires when its target is destroyed. Fallthrough, `continue`, `break`, and `return` clean up the iteration binding automatically.

Appending or removing elements in an actively iterated list raises a runtime error, including when a method or another weak reference attempts the change. Updating an object's fields and replacing a value or weak entry at an existing index are allowed. Nested loops may read the same list. Structural changes can resume once every loop over that list has exited.

## String values

`string` is an immutable UTF-8 value. Use `v_` for string bindings. A typed string variable or field starts as an empty string when it has no initializer. Double-quoted literals and backtick templates can initialize strings, pass into functions, and return from functions. Equality uses exact UTF-8 contents.

Assignment evaluates and prepares the new string before releasing the previous buffer. String parameters have independent value semantics, and temporary buffers are released when evaluation finishes.

| Operation | Behavior |
| --- | --- |
| `a + b` | Concatenates two strings into a new value. |
| `s.contains(part)`, `s.startsWith(prefix)`, `s.endsWith(suffix)` | Test exact UTF-8 content and return `bool`. |
| `s.trim()` | Returns a string with leading and trailing Unicode whitespace removed. |
| `s.replaceAll(old, replacement)` | Replaces non-overlapping matches from left to right. An empty search inserts the replacement at each code-point boundary, including both ends. |
| `s.byteLength()` | Returns the byte count as `int64`. |
| `s.codePointCount()` | Returns the Unicode scalar count as `int64`. Combining marks count separately. |

String methods use `.` on a non-null string. Use `??` to supply a value before calling a method on a nullable string.

```vo4
string lời_chào(string v_tên) {
    return `Xin chào, ${v_tên}!`;
}

void main() {
    string v_lời_chào = lời_chào("Bình");
    print(v_lời_chào);
}
```

## Class methods

Declare a method inside its class using the ordinary function declaration form. A method name starting with `_` is private to the class. Methods may access private fields and methods of their own class.

Call a method on a strong owner with `.`, or on a weak reference or embedded child with `?.`. Inside an ordinary instance method, the implicit receiver is always weak. Use `this?.` for field access and calls, including when the caller used a strong owner. Method parameters follow the function rules for `v_` and `w_`.

A call through `?.` skips argument evaluation if the receiver is absent. The receiver is checked again after argument evaluation. If the call is skipped, a value-returning method yields null. Use `??` to supply a non-null fallback.

```vo4
class ConChó {
    int64 _v_tuổi;

    void đặt_tuổi(int64 v_tuổi_mới) {
        this?._v_tuổi = v_tuổi_mới;
    }

    int64 tuổi() {
        return this?._v_tuổi ?? 0;
    }
}

void main() {
    ConChó s_chó = new ConChó();
    s_chó.đặt_tuổi(3);
    ConChó w_chó = s_chó;
    print(w_chó?.tuổi() ?? 0);
}
```

Direct reads of non-null value fields through `this?.` can be used as non-null values while the compiler can prove the receiver is alive. A string getter can use `return this?.v_tên;`. Calls, embedded ownership changes, and loops can make the compiler lose that proof. Use `??` when a potentially absent read needs to produce a non-null value.

## Constructors

Declare one `constructor(...)` inside a class. Its parameters follow the usual `v_` and `w_` rules. Call it with `new ClassName(...)` for a strong local or an embedded field, or pass its arguments to `appendNew(...)` for an embedded list element. A class with no constructor supports default initialization with no arguments.

Fields start with their type defaults before the constructor body runs. Inside a constructor, `this.` accesses the object being initialized. The compiler prohibits passing, storing, or converting constructor `this` to a weak reference, and prohibits calling ordinary methods on it. Ordinary instance methods use weak `this?.`.

An embedded replacement is published after its constructor succeeds. A failed constructor cleans up the partial object and its children. The previous child stays installed until replacement succeeds.

```vo4
class ConChó {
    string _v_tên;

    constructor(string v_tên) {
        this._v_tên = v_tên;
    }
}

void main() {
    ConChó s_chó = new ConChó("Mực");
}
```

## Single class inheritance

Declare one base class with `extends`. Public and protected fields and methods are inherited. An underscore-prefixed member stays private to the class that declared it. Reusing an inherited member name requires a valid method override.

A derived constructor may place `super(...);` first. Its arguments can use constructor parameters. The base constructor completes before the derived constructor body runs. If the base accepts zero arguments, the compiler supplies an omitted `super();`. A derived class can also use default construction when its base can be constructed without arguments.

```vo4
class ĐộngVật {
    string v_tên;

    constructor(string v_tên) {
        this.v_tên = v_tên;
    }
}

class ConChó extends ĐộngVật {
    int64 v_tuổi;

    constructor(string v_tên, int64 v_tuổi) {
        super(v_tên);
        this.v_tuổi = v_tuổi;
    }
}
```

A base-typed weak variable, field, or parameter can observe a derived object. All views share the same owner and weak control block. Cleanup invalidates weak views before reclaiming the object and releases fields from derived to base.

## Protected and virtual members

Use `protected` before a field or method declaration to allow access from the declaring class and its subclasses. The member keeps its usual ownership or value prefix. A protected member uses a name without the private underscore.

Methods use static dispatch by default. Declare a base method with `virtual` and its replacement with `override`. An override matches the base return type, parameter types, and visibility. For a protected virtual method, write `protected virtual` and `protected override`. Private methods cannot be virtual.

```vo4
class ĐộngVật {
    protected string v_tên;

    virtual string mô_tả() {
        return this?.v_tên;
    }
}

class ConChó extends ĐộngVật {
    override string mô_tả() {
        return `Chó: ${this?.v_tên}`;
    }
}
```

A virtual call selects the most-derived override on the live receiver, including when the caller holds a base-typed weak reference. The receiver stays weak throughout dispatch and the call.

## Abstract classes and interfaces

Use `abstract class` for a class that supplies shared state or behavior without allowing direct construction. An abstract class can have fields, constructors, ordinary methods, and bodyless `abstract` methods. Abstract methods are implicitly virtual. Concrete descendants must implement them with `override` before they can be constructed.

An `interface` lists public method signatures without bodies. A class declares interfaces with `implements` after its optional `extends` clause. Separate multiple interfaces with commas. A concrete class must supply a matching public implementation, which may be inherited. An ordinary method can implement an interface signature. Use `override` when replacing a virtual or abstract class method.

```vo4
interface CóÂmThanh {
    string âm_thanh();
}

abstract class ĐộngVật implements CóÂmThanh {
    abstract string âm_thanh();
}

class ConChó extends ĐộngVật {
    override string âm_thanh() {
        return "Gâu!";
    }
}

void main() {
    ConChó s_chó = new ConChó();
    CóÂmThanh w_âm_thanh = s_chó;
    print(w_âm_thanh?.âm_thanh());
}
```

An interface view is a `w_` reference to an object whose class declares that interface directly or inherits the declaration. Calls dispatch to the concrete implementation through `?.`. The interface view shares the object's owner and weak control block with its class views.

## Nullability

- A weak reference (`w_`) can be `null`. It starts as null without an initializer, can be assigned `null`, and behaves as null after its target is destroyed.
- A strong owner (`s_`) is non-null. It receives a newly constructed object at declaration and owns it until scope exit.
- Plain value types such as `int64` and `string` are non-null. Add `?` to a supported value type to allow absence. The compiler supports `int64?`, `float32?`, `float64?`, `bool?`, and `string?`. These use `v_` bindings and start as `null` without an initializer.

Nullable fields, parameters, and return values use value semantics. A present value can be assigned to its nullable counterpart. Assign `null` to clear it. Equality distinguishes absence from `0`, `false`, and `""`. Use `??` to provide a fallback when an expression might yield null.

```vo4
string? tìm_tên(bool v_tìm_thấy) {
    if (v_tìm_thấy) {
        return "Mực";
    }
    return null;
}

void main() {
    string? v_tên = tìm_tên(false);
    print(v_tên ?? "Chưa có tên");
}
```

Nullable primitives store their presence flag and payload inline. A nullable string uses the existing string copy and cleanup rules for its payload.

A weak access such as `w_chó?.v_tên` can still yield null when the receiver is absent. In that case, no field is read and the field's declared type stays `string`. Use `??` when the result needs a non-null fallback.

## Struct values

Declare inline value types with `struct`. Struct bindings and fields use `v_`. A declaration without an initializer applies the type defaults to every field, including nested fields. For a struct without a custom constructor, use `TypeName(...)` to provide one value per field in declaration order.

```vo4
struct Điểm {
    int64 v_x;
    int64? v_y;
}

void main() {
    Điểm v_điểm = Điểm(10, null);
    Điểm v_bản_sao = v_điểm;
    v_bản_sao.v_x = 20;
    print(v_điểm.v_x);
}
```

Assignment, parameters, and returns copy the complete value. `==` and `!=` compare fields of the same struct type recursively, including the presence of nullable primitive fields. Padding has no effect on equality.

This milestone supports primitive fields, nullable primitive fields, and nested structs. A class can also contain a struct field. Reading that field through a weak class reference gives a potentially absent value copy, which can be given a fallback with `??`. Assign a replacement struct through `?.` to update such a field. Direct nested mutation is supported for locals and fields reached through a live strong owner.

The compiler rejects recursive inline layouts. Structs have no independent heap allocation or weak control block. Object references and dynamic strings are prohibited in struct fields.

A struct may declare one custom `constructor(...)`. Call it as `TypeName(...)`. Its fields start at their type defaults, and it initializes them through `this.`. A custom constructor replaces the generated field-wise constructor. Default initialization of an uninitialized declaration still applies the type defaults.

Struct methods use `this.`. The compiler infers mutation from field writes and calls to mutating methods on the receiver or its nested fields. Read-only methods receive a snapshot taken before argument evaluation. Mutating methods update a writable local or a field reached through a strong owner. To update a struct field reached through a weak reference, copy the value, mutate the copy, then assign the replacement through `?.`. A mutating method cannot target a temporary, and struct `this` cannot escape.

## Multiple source files

Pass all files for one compilation unit to `vo4c`. Declarations are visible across those files, and file order does not control name resolution. An executable build requires one `void main()`. The generated C and executable use the first input file's basename. With `--emit-c`, an optional final `.c` argument selects the output path.

```powershell
vo4c main.vo4 calculations.vo4
vo4c --emit-c main.vo4 calculations.vo4 combined.c
```

Functions and methods can call themselves or one another, including across the listed files. Recursive invocations have separate local bindings and follow ordinary cleanup rules.

## Function overloads and named parameters

Top-level functions may share a name when they have different numbers of parameters. Calls select the overload by the total number of arguments. Declarations with the same name and parameter count are rejected.

Put named parameters in braces after any positional parameters. Named parameters are required in this milestone. The `required` keyword is optional. Callers supply the declared names followed by `:`, in any order, after positional arguments.

```vo4
int64 ghép(int64 v_gốc, {required int64 v_trái, int64 v_phải}) {
    return 100 x v_gốc + 10 x v_trái + v_phải;
}

void main() {
    print(ghép(1, v_phải: 3, v_trái: 2));
}
```

Arguments are evaluated from left to right as written at the call site, then passed to the matching parameter slots. If a division expression starts with a name that is also a named parameter of the selected function, enclose the positional division in parentheses to make its meaning explicit.

## Directory modules and imports

A named module begins with `module name;`. Its source directory must have the same name. The compiler uses the parent of the entry module directory as the project root. Given an entry file, it loads the `.vo4` files in that directory and in the folders of modules they import. Each file in a named module declares the same module name. Files without a module declaration can still be listed together as one unnamed compilation unit.

Place imports after the module declaration. Imports are file-local. Files in the same module can use each other's top-level declarations without an import. Circular imports are compile-time errors.

| Syntax | Available in the importing file |
| --- | --- |
| `import geometry;` | Public declarations qualified by `geometry`, such as `geometry.Point`. |
| `import geometry as geo;` | Public declarations qualified by `geo`, such as `geo.Point`. The original qualifier requires its own import. |
| `import geometry { Point, rectangle_area };` | The selected public declarations under their original names, such as `Point` and `rectangle_area(...)`. |

A file can combine qualified and selective imports of the same module. Each import binding must have a unique name in the file. A selected name also cannot conflict with a top-level declaration in the importing module. A selective import requires at least one name and allows a trailing comma. Each selected name must identify a public declaration, even if it is unused. For an overloaded function, only its public overloads are callable from another module. Wildcard imports are unsupported.

Top-level functions, classes, structs, and interfaces are module-internal unless declared `public`. A top-level name beginning with `_` stays private to its module and cannot be declared public. An underscore-prefixed class member stays private to its declaring class.

`app/main.vo4`

```vo4
module app;
import geometry as geo;
import geometry { rectangle_area };

void main() {
    print(geo.rectangle_area(2, 3));
    print(rectangle_area(6, 7));
}
```

`geometry/rectangle.vo4`

```vo4
module geometry;

int64 _multiply(int64 v_left, int64 v_right) {
    return v_left x v_right;
}

public int64 rectangle_area(int64 v_width, int64 v_height) {
    return _multiply(v_width, v_height);
}
```

Run `vo4c app/main.vo4` from the project root, or pass the path to the entry file from another directory.

## Still to specify

- The complete keyword list is deferred. For now, `x` is reserved as the multiplication operator.
- Variable reassignment and compound assignment operators.
- Default arguments, overloads distinguished by parameter type, and method or constructor overloading.
- C-style `for`, `do`/`while`, iteration over non-list collections, and `switch` syntax.
- Package manifests.
- Exact comment nesting and documentation rules.
- Explicit nullable struct types and layout queries.
