# MLang Language Syntax {#language_syntax}

This page documents recent language syntax/features that are now supported by
the compiler.

## Table of Contents

- [Namespaces and type system](#namespaces-and-type-system)
  - [Namespace blocks](#namespace-blocks)
  - [Trait objects (dyn Trait)](#trait_objects_dyn)
  - [Type aliases](#type-aliases-alias--use-type)
  - [Concepts and generic constraints](#concepts-and-generic-constraints)
  - [Numeric primitive names](#numeric-primitive-names)
  - [Checked narrow integer casts](#checked-narrow-integer-casts)
- [Conditional compilation](#conditional-compilation)
  - [Platform macros](#platform-macros)
  - [Architecture-gated functions](#architecture-gated-functions)
  - [Conditional regions](#conditional-regions)
- [Compile-time information and declarations](#compile-time-information-and-declarations)
  - [Type name property](#type-name-property-name)
  - [Static structure globals and inline arrays](#static-structure-globals-and-inline-arrays)
  - [Inline fixed-size arrays (fixedarray)](#inline-fixed-size-arrays-fixedarray)
  - [Pointer offsets and string indexing](#pointer-offsets-and-string-indexing)
  - [Typed var declarations](#typed-var-declarations-without-initializers)
  - [cexpr compile-time evaluation](#cexpr-compile-time-evaluation)
  - [ceval immediate functions](#ceval-immediate-functions)
  - [cinit static initialization](#cinit-static-initialization)
- [Control flow and errors](#control-flow-and-errors)
  - [if / else if](#if--else-if-syntax)
  - [Branch prediction hints](#branch-prediction-hints)
  - [Guarded if forms](#guarded-if-forms)
  - [Empty block warning](#empty-block-warning)
  - [Index-based loops](#index-based-loops)
  - [while guards](#while-guard-syntax)
  - [Enums with explicit backing type](#enums-with-explicit-backing-type)
  - [switch / case](#switch--case)
  - [Exceptions](#exceptions-throw-and-trycatch)
- [Functional pipelines](#functional-pipelines)
  - [Functional programming subset](#functional-programming-subset)
    - [Pipe operator](#pipe_operator)
- [Assembly and function semantics](#assembly-and-function-semantics)
  - [Inline assembly](#inline-assembly-asm)
  - [main return type defaulting](#main-return-type-defaulting)
  - [Function return type inference](#function-return-type-inference)
- [Lambda and fold expressions](#lambda--fold-expressions)
  - [Examples](#lambdafold-examples)
- [Data layout, builders, and properties](#data-layout-builders-and-properties)
  - [bit and size_of](#bit-and-size_of)
  - [Builder syntax](#builder_syntax)
    - [Forms](#forms)
    - [Declaring clause types](#declaring-clause-types)
    - [Value types](#value-types)
    - [Worked examples](#worked-example--full-struct-form)
    - [Builder diagnostics](#builder-diagnostics)
    - [Nested-sibling name collisions](#nested-sibling-name-collisions)
  - [Property fields](#property_fields)
- [See also](#see-also)

## Namespaces and Type System

### Namespace Blocks

MLang supports C++17-style namespace blocks for grouping declarations under a
qualified path:

```mla
namespace geometry::units {
    alias Distance = f32;

    struct Reading {
        let value: Distance = 0.0f;
    };

    fn average(a: Distance, b: Distance) -> Distance {
        return (a + b) / 2.0f;
    }
}

fn main() -> i32 {
    let d: geometry::units::Distance = 10.0f;
    let r: geometry::units::Reading = geometry::units::Reading {
        value: geometry::units::average(d, 14.0f)
    };
    return r.value > 0.0f ? 0 : 1;
}
```

Declarations inside the block are available by their fully qualified names, such
as `geometry::units::Reading`. Inside the namespace block, local declarations can
refer to each other by short name, so the `Reading.value` field above can use
`Distance` directly. Namespace blocks currently flatten to qualified top-level
declarations; they are for declaration ownership and naming, not separate files.

Namespace aliases shorten long qualified paths:

```mla
namespace gu = geometry::units;
alias ga = geometry::units;

fn main() -> i32 {
    let d: gu::Distance = 10.0f;
    let r: gu::Reading = gu::Reading {
        value: gu::average(d, 14.0f)
    };
    let s: ga::Reading = ga::Reading {
        value: ga::average(2.0f, 4.0f)
    };

    {
        namespace local_units = geometry::units;
        let local: local_units::Reading = local_units::Reading {
            value: local_units::average(2.0f, 4.0f)
        };
    }

    return 0;
}
```

`alias alias_name = some::qualified::path;` is the preferred short spelling for
namespace aliases. The explicit `namespace alias_name = some::qualified::path;`
form is also accepted. Namespace aliases can be declared at top level or inside
a block/function. They affect qualified names parsed after the declaration, so
`ga::Reading` resolves as `geometry::units::Reading`.

### Trait Objects (`dyn Trait`) {#trait_objects_dyn}

MLang supports explicit trait-object types for runtime dispatch at function
boundaries:

```mla
trait Summary {
    fn score(self: Self) -> i32;
}

pub struct Post {
    var score_value: i32;
};

impl Summary for Post {
    fn score(self: Post) -> i32 {
        return self.score_value;
    }
}
```

Concrete values can be passed to functions expecting `dyn Trait`:

```mla
pub fn show_score(item: dyn Summary) -> i32 {
    return item.score();
}
```

Concrete values can also be returned through a dyn return type. The compiler
creates the trait-object pair and stores a durable copy of the concrete value
behind it:

```mla
pub fn make_summary(post: Post) -> dyn Summary {
    return post;
}
```

Existing dyn values can be passed through wrappers without losing dispatch:

```mla
pub fn pass_summary(item: dyn Summary) -> dyn Summary {
    return item;
}
```

Callers may use a fully-qualified trait path when crossing module boundaries:

```mla
mod lib::summary;
use lib::summary::Post;

fn main() -> i32 {
    let post: Post = Post { score_value: 7 };
    let item: dyn lib::summary::Summary = lib::summary::make_summary(post);
    let item2: dyn lib::summary::Summary = lib::summary::pass_summary(item);
    return lib::summary::show_score(item2) == 7 ? 0 : 1;
}
```

Use `dyn Trait` when the call boundary should use runtime dispatch. Use
generic bounds such as `T: Trait` when the type should remain statically
known and monomorphized.

### Type Aliases (`alias` / `use type`)

Global alias:

```mla
alias Distance = f32;
alias SomeMap<K, V> = map<K, V>;

var distances: SomeMap<i32, str8> = {1: "near", 2: "far"};
```

Block-scoped alias (shadows outer aliases inside the block only):

```mla
alias Distance = f32;

fn main() -> i32 {
    {
        alias Distance = i32;
        let grid: Distance = 42;
        println!("grid={}", grid);
    }
    let meters: Distance = 1.5;
    println!("meters={}", meters);
    return 0;
}
```

Notes:
- Aliases can be generic (`alias Name<T> = ...;`).
- `use type Name = Type;` remains valid and equivalent. Prefer `alias` for
  ordinary type alias declarations; keep `use` for imports.
- Alias overlap in the same scope is rejected with a location-based diagnostic
  (`file.mla:row:column`), pointing to both current and previous declarations.
- Aliases are removed from scope when leaving the defining block.

### Concepts and Generic Constraints

For a guided introduction and runnable examples, see
[Concepts and Structural Requirements](concepts.md).

MLang supports C++20-style named concepts as compile-time boolean predicates:

```mla
concept Integral<T> = type_id(T) == i32 || type_id(T) == i64;
concept Same<T, U> = type_id(T) == type_id(U);
concept Whole32<T> = Integral<T> && Same<T, i32>;

generic<T> where Integral<T>
fn twice(value: T) -> T {
    return value + value;
}

fn main() -> i32 {
    static_assert!(Integral<i32>);
    static_assert!(!Integral<f64>);
    let value: i32 = 21;
    return twice(value) == 42 ? 0 : 1;
}
```

Concepts take explicit type arguments and produce `bool` values during
compilation. Type aliases are resolved before checking a concept. Use
`type_id(T)` to inspect a bound type and compare it with a builtin type name or
another `type_id(...)` result. `&&` and `||` short-circuit, so an unnecessary
branch of a predicate is not evaluated. Predicates must produce `bool`;
recursive concept evaluation, unknown concepts, and wrong argument counts are
compile errors.

`where Predicate` constrains a declaration; `req(...) { ... }` is a boolean
expression that checks operations. Use `generic<T> where req(value: T) {
value + value; }` for an inline structural constraint. Inside requirement bodies,
`where Predicate;` checks a nested boolean predicate. The former `requires`
spelling is rejected with `MLANG-E1020`; use `where` or `req` according to the
intended operation. See
[where_constraints_demo.mla](../examples/where_constraints_demo.mla) and
[req_expression_demo.mla](../examples/req_expression_demo.mla) for
runnable examples of both cases.

A `where` clause follows the generic parameter list and precedes the function
declaration. Unary concepts can also use the existing parameter-bound syntax:

```mla
generic<T: Integral>
fn identity(value: T) -> T { return value; }

struct IntegerBox<T: Integral> {
    var value: T;
};
```

Bounds can combine concepts and existing nominal traits with `+`. Concepts
provide predicates over types; traits continue to specify implementations and
methods. A concept does not require an `impl` declaration. A failed function
constraint removes that overload before its body is instantiated. A failed
struct bound rejects the type argument.

Constrained overloads can share a signature with a fallback:

```mla
generic<T>
fn category(value: T) -> i32 { return 0; }

generic<T> where Integral<T>
fn category(value: T) -> i32 { return 1; }

generic<T> where Whole32<T>
fn category(value: T) -> i32 { return 2; }
```

After comparing ordinary argument conversion costs, the compiler prefers a
strictly stronger constraint. Named concepts are expanded through `&&` and
`||` for this comparison: `Whole32<T>` refines `Integral<T>`, and a concept is
stronger than a disjunction containing that concept. Atomic requirements share
identity when they come from the same concept definition with the same type
arguments. Two independent predicates are not ordered merely because they
happen to produce the same result. Incomparable best candidates are ambiguous.
A non-generic overload retains priority over an equally good generic
specialization. Losing generic overload bodies are not instantiated.

Constraints also apply to generic `cexpr fn` calls. A variadic generic function
can constrain its deduced fixed type parameters; concept applications do not
expand type packs. Concept values work in `static_assert!`, `cexpr` declarations,
`cexpr if`, and ordinary boolean expressions without runtime registration.

Concept declarations may be `pub` and may appear inside namespaces. Normal
module visibility applies, including private helper concepts used by a public
concept or constrained function. Wildcard imports, specific concept aliases,
module aliases, and qualified queries such as
`std::concepts::integral<i32>` are supported.

The `std::concepts` module supplies `same_as`, `integral`, `signed_integral`,
`unsigned_integral`, `floating_point`, and `arithmetic`. See
@ref examples/concepts_demo.mla "concepts_demo.mla" for a runnable example.

Structural requirements can test the operations supported by a type without
executing them:

```mla
mod std::concepts;
use std::concepts::*;

concept Addable<T> = req(a: T, b: T) {
    a + b;                         // Simple: the expression must be valid.
    typename T;                    // Type: the type must exist.
    { a + b } -> same_as<T>;        // Compound: constrain the result type.
    where arithmetic<T>;        // Nested: the predicate must be true.
};

generic<T> where Addable<T>
fn add(a: T, b: T) -> T { return a + b; }
```

The parameter list introduces local names with types, without constructing
objects. Both `req(a: T)` and C++-style `req(T a)` are accepted.
Omit the list for `req { ... }`. Parameters cannot be `void`, duplicated,
variadic, or have default arguments. They are visible only in that requirement
body. A req-expression written inside a function can also refer to its
surrounding locals; a named concept uses its own definition scope.

Requirements are checked in order and stop at the first failure. Substitution
failure, a missing member, an invalid operation, an inaccessible member, or an
unmatched call makes the expression `false`. A simple requirement tests
well-formedness, so `false;` is satisfied. A nested requirement such as
`where false;` is not satisfied, and its expression must be a compile-time
boolean. Runtime parameter values cannot satisfy nested predicates.

Use `typename SomeType;` or `type SomeType;` to test a type, including an alias
or a generic instantiation with bounds. Compound requirements may omit the
arrow, or use a unary concept (`{ a + b } -> integral;`). With a concept argument
list, the compiler inserts the expression's result type as the first argument:
`{ a + b } -> same_as<T>;` checks `same_as<Result, T>`. Ordinary module visibility
and qualified concept names apply. These are MLang expression types; no C++
`decltype((expr))` value-category rules are introduced.

`{ expression } noexcept;` additionally requires the expression to contain no
potentially throwing calls. Builtin scalar operations satisfy this condition.
MLang functions currently have no non-throwing declaration annotation, so calls
to ordinary functions or methods are conservatively considered potentially
throwing, even if their bodies happen not to throw.

Structural checks never execute expressions, instantiate called generic bodies,
or emit their operations into the program. Arithmetic runtime faults and raw
pointer runtime safety checks do not run: `req { 1 / 0; }` is satisfied,
and a typed pointer may be dereferenced in a requirement without an `unsafe`
block. Normal type, visibility, and reference mutability rules still apply.

A structural req-expression forms an atomic constraint. Reusing a named
concept preserves that atom's identity for overload ordering; independently
written requirement bodies are not inferred to refine each other. Compose
named concepts with `&&` to express refinements.

Trailing constraint clauses, abbreviated `auto` parameters, and C++ associated
type declarations inside structs are not implemented.

### Numeric Primitive Names

Available primitive floating-point types:
- `f32`
- `f64`

Decimal literals use `f64` by default, while the `f` suffix selects `f32`.
Scientific notation is supported with either `e` or `E`, an optional exponent
sign, and integer or fractional mantissas.

```mla
let threshold: f64 = 9.0e15;
let noise: f64 = 1e-20;
let gain: f32 = 1.25E+2f;
```

String type spellings:
- `str8` is the UTF-8 string type.
- `str16` is the UTF-16 string type.

String literals support common escapes plus byte-valued hexadecimal escapes:

```mla
let plain: str8 = "hello\n";
let colored: str8 = "\x1b[38;2;164;255;82mhello\x1b[0m";
```

Use `\xNN` for terminal escape bytes such as `\x1b` (`ESC`).

### Floating-point formatting

The `format!`, `print!`, `println!`, `eprint!`, and `eprintln!` macros support
floating-point precision and presentation for `f32` and `f64`.

```mla
let frequency: f64 = 1679450000.0;
let digits: i32 = 3;
println!("{:.2}", frequency / 1e6);        // 1679.45
println!("{:.digits$}", frequency / 1e6); // 1679.450
println!("{:.3e}", frequency);          // 1.679e+09
```

- `{}` retains the default six decimal places.
- `{:.N}` or `{:.Nf}` formats exactly N decimal places.
- `{:e}` and `{:E}` use scientific notation. A precision specifies digits after
  the decimal point.
- `{:g}` and `{:G}` choose fixed or scientific notation. A precision specifies
  significant digits.
- A numeric width before the precision sets the minimum field width, such as
  `{:10.2f}`. A leading zero pads with zeros.
- `{:.digits$}` obtains precision from a named integer argument or local
  variable. Supply a nonnegative precision representable as `i32`.

### User-Defined Literal Suffixes

Define a suffix operator with `fn operator "" _suffix(...) -> Type`:

```mla
cexpr fn operator "" _ms(value: u64) -> u64 {
    return value * 1000u64;
}

fn operator "" _ms(value: f64) -> f64 {
    return value * 1000.0;
}

fn operator "" _label(value: str8) -> str8 {
    return value;
}

fn main() -> i32 {
    cexpr delay_us: u64 = 25_ms;
    let fractional_us: f64 = 1.5_ms;
    let label: str8 = "delay"_label;
    println!("{}: {} us, {} us", label, delay_us, fractional_us);
    return 0;
}
```

This is a compiler feature: the lexer recognizes the suffixed literal, and the
parser lowers it to a typed operator call. No runtime registration or macro is
required. The result has the operator's declared builtin type.

| Literal form | Operator parameter |
| --- | --- |
| `42_unit`, `0x2A_unit`, `0b101010_unit` | `u64` |
| `1.5_unit`, `.5_unit`, `1._unit`, `1e3_unit`, `2.5e-1_unit` | `f64` |
| `"hello"_unit` | `str8` (with the usual string escape decoding) |

Each declaration takes exactly one value parameter of the listed builtin type.
The same suffix may have one operator for each of the three input categories;
integer literals do not fall back to a floating-point overload. Return types
are builtin integers, `bit`, `bool`, `f32`, `f64`, `str8`, or `str16`. Custom
struct, container, pointer, and reference signatures are not accepted.

Suffixes must start with `_` and contain at least one additional letter, digit,
or underscore. Remaining characters are limited to letters, digits, and underscores. A suffix must directly
follow its literal. Both `operator""_ms` and `operator "" _ms` work in a
declaration. Existing builtin suffixes such as `u8`, `i64`, and `f` keep their
meaning; do not combine a builtin suffix and a user-defined suffix.

The suffix call binds to the literal before surrounding operators:
`-2.5_unit` negates the result of `2.5_unit`. For example, if the operator adds
one, `-2.5_unit` means `-(operator(2.5))`, not `operator(-2.5)`. Decimal,
hexadecimal, and binary integer inputs are checked against the full `u64`
range; floating-point inputs must be representable as finite `f64` values.

Declare numeric operators with `cexpr fn` to use their results in `cexpr`
expressions and declarations. Ordinary operators run as normal function calls.
The existing compile-time evaluator does not evaluate string-valued operators.
Operators are top-level or namespace declarations, rather than methods,
generic templates, raw-token operators, or character literal operators.

Use `pub fn` (or `pub cexpr fn`) and `use module_name::*;` to import suffixes
from a module. Normal module visibility applies. Missing categories, invalid
signatures, duplicate definitions, and out-of-range inputs are compile errors.

See @ref examples/user_defined_literals_demo.mla
"user_defined_literals_demo.mla" for a runnable example.

### Checked Narrow Integer Casts

`narrow_cast<T>(value)` converts between integer types while preserving the
original numeric value:

```mla
fn to_index(value: i32) -> u32 {
    return narrow_cast<u32>(value);
}
```

The compiler rejects an out-of-range constant in every build with
`MLANG-E2009`, including negative-to-unsigned conversions:

```mla
let invalid: u32 = narrow_cast<u32>(-1i32);
```

For runtime values, `-O0` and `-Og` insert a representability check. Failure
prints `narrow_cast panic at <file>:<line>` with the target type and aborts.
Optimized release builds emit only the unchecked cast. The initial
implementation supports integer source and target types, including `bit`.

## Conditional Compilation

### Platform Macros

MLang supports builtin platform macros for multiplatform source selection:

- `windows!()`
- `posix!()`
- `linux!()`
- `macos!()`
- `x64!()`
- `aarch64!()`

These evaluate to compile-time boolean values, so they work in normal control
flow and in `static_assert!`.

Example:

```mla
static_assert!(windows!() || posix!());

if windows!() {
    println!("windows code path");
} else if posix!() {
    println!("posix code path");
}
```

### Architecture-Gated Functions

MLang supports compile-time architecture-gated function definitions with:

- `#[x86-64]`
- `#[aarch64]`

Only the matching function definition is included in the compiled program.
This is useful for inline asm implementations that would otherwise fail
validation on the wrong target.

Example:

```mla
#[aarch64]
fn arch_sum(lhs: i64, rhs: i64) -> i64 {
    return asm aarch64(i64, "add $0, $1, $2", lhs, rhs);
}

#[x86-64]
fn arch_sum(lhs: i64, rhs: i64) -> i64 {
    return asm x64(i64, "movq $1, $0\naddq $2, $0", lhs, rhs);
}
```

### Conditional Regions

For `#ifdef`-style source filtering, MLang supports raw conditional regions
that are removed before parsing.

Supported region tags:
- `[windows] ... [/windows]`
- `[posix] ... [/posix]`
- `[linux] ... [/linux]`
- `[macos] ... [/macos]`
- `[x86-64] ... [/x86-64]`
- `[aarch64] ... [/aarch64]`

Example:

```mla
[windows]
fn platform_name() -> str8 {
    return "windows";
}
[/windows]

[posix]
fn platform_name() -> str8 {
    return "posix";
}
[/posix]
```

Use these regions when non-matching code should be ignored completely by the
compiler, for example with duplicate definitions or target-specific asm.

## Compile-Time Information and Declarations

### Type Name Property (`.name`)

Values expose a read-only synthetic `.name` property for logging static type
names:

```mla
let i: i32 = 12;
println!("{}", i.name);  // i32
```

For collection values, the returned name includes inner types when available:
- `list<i32>`
- `array<i32, 4>`
- `map<str8, i32>`

If a struct defines a real field named `name`, normal field access is used
instead of the synthetic type-name property.

### Static Structure Globals and Inline Arrays

Structure-valued globals accept constant field initializers, including nested
structures, declaration-site defaults, integer expressions, UTF-8 strings, and
addresses of globals. Forward and cyclic global addresses are resolved after all
global storage has been declared. Globals used by imported functions are included
once across transitive and diamond imports, preserving shared state. Initializers
never run a constructor or allocate
at startup; an initializer that needs runtime evaluation is rejected.

```mla
struct Calibration { var offset: i32{-7}; var scale: i32{1000}; };
struct Climate { var label: str8; var calibration: Calibration; };
var climate: Climate = Climate { label: "winter" };
```

### Inline Fixed-Size Arrays (fixedarray)

See the [dedicated fixedarray guide](fixedarray.md) for a comparison with
`array<T, N>`, a runnable demo, and initialization and storage rules.

`fixedarray<T, N>` stores exactly `N` elements inline. It is a value type: copying
or returning it copies its storage, so returned arrays never point into a dead
stack frame. Local storage is on the stack, global storage is static, and fields
are part of their enclosing structure. The array itself needs no heap buffer.

```mla
var pressures: fixedarray<i32, 4> = [10133, 9546, 8988, 8456];
struct Sample { var values: fixedarray<i32, 3>; };

fn make_sample() -> fixedarray<i32, 3> { return [10, 20, 30]; }

fn example() -> i32 {
    var values: fixedarray<i32, 3> = make_sample();
    values[1] = 42;
    let padded: fixedarray<u8, 3> = [200]; // remaining elements are zero
    let repeated: fixedarray<i32, 3> = [6; 3];
    static_assert!(size_of(fixedarray<i32, 3>) == 12);
    return values[1] + i32(padded[1]) + repeated[2];
}
```

`len()` and `capacity()` both return `N`; `is_empty()` is true for `N == 0`.
Checked indexing and iteration are supported, including nested fixed arrays.
Indexed writes need `var` or an exclusive `&mut` reference. There are no resizing
methods or implicit conversions to the list ABI. Existing `array<T, N>`,
`multiarray`, and `list<T>` retain their previous representation and behavior.
An inline array is copyable when its elements are copyable; otherwise existing
move and borrow rules apply to its elements.

### Pointer Offsets and String Indexing

Within `unsafe`, typed raw pointers support `pointer + integer`,
`integer + pointer`, `pointer - integer`, `pointer[index]`, and indexed writes.
Offsets are measured in elements, rather than bytes. Subtraction of pointers
with matching element types returns an `i64` distance in elements. The caller
must keep arithmetic and dereferences within valid live storage. Matching raw
pointer types also support `==` and `!=` comparisons.

```mla
fn next(pointer: ptr<i32>) -> ptr<i32> {
    unsafe { return pointer + 1; }
}
```

Pointer operations preserve borrow provenance: offsets cannot turn a shared
borrow into a writable pointer or let a pointer to local storage escape. Null
checks still run in `unsafe`.

`str8[index]` returns a UTF-8 byte (`u8`); `str16[index]` returns a UTF-16 code unit
(`u16`). Indexing is read-only and checks against the terminating zero, which may
itself be read. Negative indices and indices beyond that terminator abort.
String indexing performs no allocation and does not require `unsafe`. It scans
to the requested unit, so iterating with repeated string indexing is quadratic;
use a typed raw buffer for large sequential scans when its bounds are known.

### Typed `var` Declarations Without Initializers

A typed `var` declaration with no initializer is zero-initialized.

Examples:

```mla
var count: i32;          // 0
var count2: i32 {};      // 0
var ready: bool;         // false
var ready2: bool {};     // false
var next: ptr<i32>;      // null
var next2: ptr<i32> {};  // null
```

Dereferencing a raw pointer requires `unsafe`, but `unsafe` does not disable
null checks. A pointer known to be null is rejected at compile time; unknown raw
pointers are checked at runtime before load or store. Dereference assignment
accepts a pointer expression, including a pointer stored in a struct field;
the pointer can be used in place without copying it out of a borrow-owning
aggregate.

### Compound Assignment

Mutable targets support `+=`, `-=`, `*=`, `/=`, `%=`, `&=`, `|=`, `^=`,
`<<=`, and `>>=` with the corresponding binary operator type rules.
`^=` performs bitwise XOR.

```mla
var i: i32 = 3;
i += 1;  // 4
i *= 2;  // 8
i ^= 2;  // 10
i &= 7;  // 2
```

### Nested References and Pointers

Nested mutable references work for both primitive values and structs. A local
`&mut T` binding stores a checked reference to `T`; borrowing that binding with
`&mut` supplies a parameter of type `&mut &mut T`.

```mla
struct Counter { var value: i32; };

fn increment(reference: &mut &mut Counter) -> void {
    (*reference).value += 1;
}

fn main() -> i32 {
    var counter = Counter { value: 9 };
    var reference: &mut Counter = &mut counter;
    increment(&mut reference);
    return counter.value == 10 ? 0 : 1;
}
```

As with other `&mut` parameters, the parameter name accesses the borrowed slot's
contents. Here those contents are the inner reference: `*reference` accesses
`T`, and `(*reference).field` accesses a struct field. This requires no `unsafe`
block. Further nesting and forwarding through named functions are supported.
Each level preserves its pointee type and mutability; neither a shared inner
reference nor a shared outer parameter grants write access to the value.

Declare the inner binding with `var` to borrow its storage mutably. Reference
bindings require a matching `&value` or `&mut value` initializer and cannot be
null or implicitly zero initialized. A single `&mut value` for an `i32` does not
match an `&mut &mut i32` parameter. Borrow checking keeps the original value
reserved while the nested borrow remains in use.

The current support allows mutation of the referenced value. Rebinding the
inner reference through a nested parameter or borrowed slot is rejected until
the compiler can track the replacement's lifetime at the caller. Stored
references cannot escape through returns or global stores without a proven
lifetime. Use explicit pointers for existing pointer replacement operations.

See @ref examples/nested_mutable_references_demo.mla
"nested_mutable_references_demo.mla" for a runnable integer and struct example.

For explicit pointer indirection, use `ptr<ptr<T>>`. The outer pointer addresses
storage containing an inner `ptr<T>`; assigning through the outer pointer
replaces the inner pointer. Pointer dereferences require `unsafe` and remain
subject to borrow checking.

```mla
fn select_second(first: ptr<i32>, second: ptr<i32>) -> ptr<i32> {
    var selected: ptr<i32> = first;
    let slot: ptr<ptr<i32>> = &mut selected;
    unsafe { *slot = second; }
    return selected;
}
```

See @ref examples/nested_pointer_demo.mla "nested_pointer_demo.mla" for a
runnable example of explicit pointer replacement.

### Local Borrow Checking

Taking `&value` creates a shared borrow, while `&mut value` creates an
exclusive borrow. The compiler tracks their source places, rejects conflicting
reads, writes, moves, or overlapping borrows, and releases local borrows after
their last use. It can distinguish disjoint struct fields when their paths are
known.
Writes through a pointer known to represent a shared borrow are rejected even
inside `unsafe`; an untracked raw pointer remains governed by unsafe rules.
When a visible function body writes through a `ptr<T>` parameter, passing it a
known shared borrow is rejected; this effect is followed through named helper
and method calls. Opaque functions without a body are conservatively assumed
to mutate pointer parameters; opaque callable parameters with `ptr<T>` inputs
are treated the same way. Callers must pass an exclusive borrow. Untracked raw
pointers remain governed by unsafe rules.
Passing a borrow of local storage to an opaque pointer parameter also requires
`unsafe`, because the callee may retain it; the unsafe caller is responsible
for that lifetime.

An exclusive pointer can be reborrowed with `&mut *pointer`. While the child
reborrow is live, accesses through the parent pointer are rejected. When the
child's last use ends, the parent pointer becomes usable again and its original
exclusive borrow remains active.

A visible function may return a pointer parameter directly, including through
a local pointer alias or a chain of other visible forwarding functions. At the
call site, the returned pointer keeps the corresponding argument borrow alive
until the result's last use. Returning a pointer loaded indirectly through
another pointer is not treated as forwarding: the compiler cannot prove that
the loaded pointer has the same lifetime as the pointer parameter. Opaque
functions retain the existing unsafe boundary for local pointer arguments.

Methods that return a pointer field from `self` or forward a pointer parameter
preserve that field or argument's borrow at the call site. For methods whose
pointer result cannot be summarized from those sources, the compiler
conservatively tracks the receiver and pointer arguments.

An aggregate that stores a borrow keeps the borrowed place reserved while that
aggregate remains live. A struct literal may retain multiple exclusive
borrows when their source places are disjoint; overlapping borrows are
rejected. Copying an aggregate containing an exclusive borrow with `std::copy`
or extracting its exclusive pointer is rejected, and the aggregate cannot
outlive the borrowed local. Appending multiple exclusive borrows to a list is
also supported when their source places are known to be disjoint; dynamic or
unknown places are treated conservatively as overlapping. Passing an aggregate
with a local shared borrow by value is allowed only when the compiler proves
the visible, non-generic struct-parameter function reads scalar fields directly
or scalar values through its borrowed pointer fields (including local pointer
aliases) without returning, storing, passing, or mutating those pointers.
Opaque functions, unproven overloads, and aggregates containing exclusive
local borrows remain rejected.
Shared borrows in aggregates continue to track their individual source places.

Struct values follow the same rule: every field starts at its zero value.
The explicit `{}` form requests zero-initialized storage in the same style as
C++ value-initialization.

```mla
struct PairStamp {
    var left: i64;
    var right: i64;
};

fn main() -> i32 {
    var stamp: PairStamp;
    var copy: PairStamp {};
    return (stamp.left == 0 && copy.right == 0) ? 0 : 1;
}
```

For derived structs, zero-initialization covers both the derived fields and the
inherited base fields.

This is equivalent to explicit zero/default construction for the declared
storage. `let` declarations are different: they still require an initializer.

The compiler warns when zero-initialization is implicit:

```mla
var stamp: PairStamp;    // warning: implicit zero-initialization
var copy: PairStamp {};  // no warning
```

Use `{}` when you want the zero-initialization intent to be explicit in source.

### `cexpr` Compile-Time Evaluation

MLang supports explicit compile-time evaluation with the `cexpr` keyword.

Use `cexpr(expr)` when an expression must be folded during compilation:

```mla
fn main() -> i32 {
    let mask: i64 = cexpr((1 << 5) | 3);
    return mask == 35 ? 0 : 1;
}
```

Functions can opt in to compile-time calls with `cexpr fn`:

```mla
cexpr fn twice(x: i32) -> i32 {
    return x * 2;
}

fn main() -> i32 {
    static_assert!(twice(21) == 42);
    let value: i32 = cexpr(twice(21));
    return value == 42 ? 0 : 1;
}
```

The same function may also be written with a postfix specifier:

```mla
fn twice(x: i32) cexpr -> i32 {
    return x * 2;
}
```

`cexpr fn` also supports first-version floating-point arithmetic:

```mla
cexpr fn midpoint(a: f32, b: f32) -> f32 {
    return (a + b) / 2.0f;
}

fn main() -> i32 {
    static_assert!(midpoint(2.0f, 4.0f) == 3.0f);
    let value: f32 = cexpr(midpoint(8.0f, 10.0f));
    return value > 8.9f && value < 9.1f ? 0 : 1;
}
```

Compile-time functions can be generic. Type parameters are declared with
`generic<T, Y>` before `cexpr fn`, and `type_id(T)` can be used in `cexpr if`
conditions to select branches by the concrete compile-time argument type:

```mla
alias SomeType = i64;
alias SomeOtherType = f64;

struct Marker {
    var value: i32;
};

generic<T, Y>
cexpr fn pick(item: T, item2: Y) {
    cexpr if type_id(T) == SomeType {
        return item * 2;
    } else if type_id(T) == SomeOtherType {
        return 30;
    } else if type_id(T) == Marker {
        return 7;
    } else {
        return item2;
    }
}
```

Struct arguments are supported for this type-dispatch use case: the compiler
tracks the argument's type, not its fields. Trying to materialize a struct value
with `cexpr(marker)` or read struct fields during compile-time evaluation is a
compile-time error.

Compile-time values can be declared with `cexpr name: Type = expr;`. The
initializer must be compile-time evaluable:

```mla
cexpr Steps: i32 = 21;
cexpr Gain: f32 = 1.5f;

fn main() -> i32 {
    static_assert!(Steps * 2 == 42);

    cexpr Local: i32 = Steps * 2;
    let value: i32 = cexpr(Local);
    return value == 42 ? 0 : 1;
}
```

`cexpr if` selects a branch during compilation. The condition must be
compile-time evaluable, and only the selected branch is lowered:

```mla
cexpr UseFastPath: bool = true;

fn main() -> i32 {
    cexpr if UseFastPath {
        return 0;
    } else if false {
        return missing_other_symbol();
    } else {
        return missing_runtime_symbol();
    }
}
```

Current first-version constraints:
- `cexpr` currently supports integer, floating-point, and `bool` values.
- `cexpr fn` bodies support compile-time-evaluable expressions, local
  `let`/`var` declarations, assignment, `if`/`else`, nested blocks, and
  `return`.
- `generic<T, ...> cexpr fn` supports one or more type parameters for
  compile-time calls, with `type_id(T)` usable in compile-time conditions.
- Struct arguments can participate in `type_id(T)` dispatch, but struct fields
  and struct constants are not compile-time evaluable yet.
- `cexpr if` currently supports block bodies, `else if` chains, and an
  optional `else` block.
- Calling a non-`cexpr fn` from `cexpr(...)` is rejected.

### `ceval` Immediate Functions

`ceval fn` requires every call to evaluate during compilation, including calls
in ordinary runtime expressions. Unlike `cexpr fn`, it never provides a runtime
function body. `fn name(...) ceval -> T` is the equivalent postfix spelling;
`pub`, generic type parameters, and numeric literal operators are supported.

```mla
ceval fn twice(value: i32) -> i32 {
    return value * 2;
}

fn main() -> i32 {
    cexpr Seed: i32 = 21;
    let answer: i32 = twice(Seed); // Evaluated now; no cexpr(...) needed.
    return answer == 42 ? 0 : 1;
}
```

All arguments must be compile-time evaluable, even if the function ignores
one of them. Calls can use literals, `cexpr` constants, and other compile-time
calls. An ordinary `let` or `var` does not become a compile-time constant just
because its initializer is a literal. Immediate functions cannot be stored as
runtime callbacks; use a normal `fn` or `cexpr fn` for that purpose. `main`
cannot be immediate.

The evaluator has the same scalar-value and statement restrictions described
for `cexpr`: integer, floating-point and boolean results, local declarations,
assignment, conditionals, and nested calls. Argument packs and C-style variadic
parameters are not supported for immediate functions. Structure arguments
(including the opaque type-dispatch arguments accepted by `cexpr fn`) and
structure-valued results are not supported by `ceval` yet.

See [ceval_demo.mla](../examples/ceval_demo.mla) for a runnable example and
commented examples of rejected runtime arguments and callbacks.

### `cinit` Static Initialization

`cinit` requires a variable's initializer to be representable as static data.
It does not make the variable immutable. At module scope, write `cinit var`;
inside a function, write `cinit static var` (or `static cinit var`). Automatic
local variables cannot use `cinit`.

```mla
ceval fn initial_count() -> i32 { return 40; }

cinit var total: i32 = initial_count();

fn next() -> i32 {
    cinit static var counter: i32 = initial_count();
    counter += 1;
    return counter;
}

fn main() -> i32 {
    total += 2;
    return total == 42 && next() == 41 && next() == 42 ? 0 : 1;
}
```

The initializer may use scalar constant expressions, `cexpr`/`ceval` calls,
structure literals and field defaults, inline `fixedarray` literals, UTF-8
string literals, and addresses of globals. All aggregate elements and fields
must also be statically initializable. Explicit zero initialization (`{}`)
and typed declarations without an initializer are supported. An ordinary
runtime function call or a read of a runtime variable is rejected, even if an
optimizer could fold it.

A local `cinit` static is initialized directly in the executable: it has no
first-call guard, initializer call, or runtime allocation. Later calls observe
mutations to the same storage. This does not make concurrent mutation atomic
or synchronized. Existing ordinary `static var` behavior is unchanged.

Module globals already require constant initializers in MLang; `cinit` makes
that requirement explicit and also provides guaranteed static initialization
for local statics. Unlike a `cexpr` declaration, it provides mutable storage.

See [cinit_demo.mla](../examples/cinit_demo.mla) for a runnable example with
mutable structure and inline-array globals, zero initialization, and a local
static counter.

### Variadic generic functions

Runtime generic functions support a trailing type parameter pack and a
corresponding trailing function parameter pack. Each argument retains its
concrete type, and the compiler specializes the function for those types:

```mla
generic<Args...>
fn sum(args: Args...) -> i32 {
    return (args + ...);
}

generic<Args...>
fn forward_sum(args: Args...) -> i32 {
    return sum(args...);
}

fn main() -> i32 {
    return forward_sum(10, 20, 12); // 42
}
```

`args...` expands a named parameter pack into individual call arguments. It
works in function, method, and callable-value calls, including calls to another
variadic generic function. Ordinary arguments may appear before or after an
expansion. An empty pack contributes no arguments. Expanding a name that is not
a parameter pack is an error.

Fixed parameters and fixed generic types may precede the pack:

```mla
generic<T, Args...>
fn push_all(values: &mut list<T>, args: Args...) -> void {
    static_assert!((is_constructible<T>(args) && ...));
    (values.push(args), ...);
}
```

Pack folds support `+`, `*`, `&&`, `||`, and comma. A comma fold evaluates its
expression once per argument in order, which also allows heterogeneous packs
such as `(args.release(), ...)`. Numeric folds require matching numeric types.
The existing logical pack folds evaluate every element.

Current scope is runtime free functions with inferred type arguments, one
trailing type pack, and one trailing value pack whose type names that pack.
Variadic structs, aliases, type-argument expansion, arbitrary expression
expansion such as `transform(args)...`, and C++ forwarding references are not
supported. Packs follow the ordinary MLang ownership and borrowing rules.

See [the variadic logging example](../examples/variadic_logging/README.md)
for forwarding mixed arguments and collecting their formatted values in order.

## Control Flow and Errors

### `if` / `else if` Syntax

Plain block form (preferred):

```mla
if x == 1 {
    println!("one");
} else if x == 2 {
    println!("two");
} else {
    println!("other");
}
```

Legacy plain-colon form remains accepted, but emits a warning when no guard is
present:

```mla
if x == 1: { println!("one"); } // warning: plain if/else-if with ':' is discouraged
```

### Branch Prediction Hints

Prefix a runtime `if` with `likely` when its condition is expected to be true
most of the time, or with `unlikely` when it is expected to be false:

```mla
likely if value > 0 {
    handle_positive(value);
} else unlikely if value == 0 {
    handle_zero();
} else {
    handle_negative(value);
}
```

The prefix is an optimization hint only: it does not change condition results
or which branch executes. The compiler emits LLVM branch-weight metadata so
optimization and code-layout passes can favor the expected path.

The hint can also describe the expected initial value of a boolean binding:

```mla
likely let connected: bool = connect(input);
unlikely var retry: bool = should_retry(input);
likely let inferred = input.is_valid();
```

These forms emit the corresponding `llvm.expect.i1` intrinsic. For a mutable
`var`, the prediction applies only to its initializer; later assignments do
not inherit it. Both explicitly typed and inferred boolean declarations are
accepted. A non-boolean initializer is rejected with `MLANG-E2002`.

Whitespace and comments may appear between the hint and `if`, `let`, or `var`,
so an indented or split form is equivalent:

```mla
likely
    if ready {
        run_fast_path();
    }
```

For an `else if` chain, put the hint after `else`, as in
`else likely if condition { ... }`. A plain `else` cannot take a hint because
it has no condition of its own. `likely` and `unlikely` are reserved keywords;
using either anywhere other than immediately before a runtime `if` or boolean
`let`/`var` declaration produces `MLANG-E1018`.

See @ref examples/branch_prediction_demo.mla
"branch_prediction_demo.mla" for a runnable example.

### Guarded `if` Forms

Guard form with explicit condition + trailing guard expression:

```mla
if x >= 0: (x < 10 || x > 100) {
    println!("guard passed");
}
```

`if let`/`if var` guarded forms are supported with:
- typed initializer (`let i: i32 = expr`)
- untyped initializer (`let i = expr`)
- equality initializer (`let i == expr`)

Examples:

```mla
if let i: i32 = some(): i >= 0 && i < 10 {
    println!("i={}", i);
}

if let i == some(): ((i < 0 && i > -30) || (j > 3 && j < 5)) {
    println!("hello");
}

else if var i: i32 = some(): i >= 0 && i < 2 {
    i = 15;
}
```

Complex nested boolean guards are supported in `if` and `else if`.

### Empty Block Warning

Empty blocks are valid syntax, but emit a compiler warning:

```mla
if flag {
}
```

Diagnostic:
- `file.mla:row:column: warning: empty block`

### Index-Based Loops

Use a range and subscripting to iterate a list by index:

```mla
let values: list<i32> = [10, 20, 30];

for i in 0..values.len() {
    println!("{}: {}", i, values[i]);
}
```

The range `0..values.len()` excludes the upper bound, so the indices are
`0`, `1`, and `2`. Use `..=` when the upper bound should be included.
Container lengths use `.len()`.

For manual index control, use `while`:

```mla
var i: i64 = 0;
while i < values.len() {
    println!("{}: {}", i, values[i]);
    ++i;
}
```

C-style `for(init; condition; step)` headers are not supported. The `while`
form evaluates its condition before each iteration. If you use `continue`,
ensure the index advances before that path skips the increment.

When both the index and value are needed, use index/value iteration:

```mla
for (i, value) in values {
    println!("{}: {}", i, value);
}
```

Indices start at zero. See [the runnable loop example](../examples/for_loop_example.mla)
for all three forms and inclusive range iteration.

### `while` Guard Syntax

Plain form (preferred):

```mla
while i < n {
    i += 1;
}
```

Guarded form:

```mla
while i < n: j < i && (n == m) {
    i += 1;
}
```

Notes:
- `:` is optional for plain `while cond { ... }`.
- Using `:` without a trailing guard expression is accepted but warns that it is redundant.

### Enums with Explicit Backing Type

Enums can declare explicit integer backing storage:

```mla
enum Status : i64 {
    Invalid = 1,
    Success = 2,
};
```

String-backed enums are also supported with `str8`:

```mla
enum HttpMethod : str8 {
    Get = "GET",
    Post = "POST",
    Patch = "PATCH",
};
```

Compatibility and diagnostics:
- Values must fit the declared backing type.
- Compiler errors include `file.mla:row:column` locations for invalid values.
- Compatible enum values can be referenced across enums when representable in
  the target enum backing type.
- Nested enum declarations (`Outer::Inner`) are supported.
- `str8`-backed enums support string literal values and same-enum value reuse.
- String-backed enums can be compared with `str8`, matched, switched on,
  iterated, printed, and reassigned.

Hex integer literals are accepted in expressions and enum values:

```mla
enum ErrorMask : u32 {
    None = 0x00,
    Retry = 0x10,
    Fatal = 0x2A,
};
```

See also:
- `examples/enum_print_demo.mla`
- `examples/enum_string_hex_demo.mla`

### `switch` / `case`

MLang supports block-style `switch` statements with direct `case value: { ... }`
syntax.

Example:

```mla
enum SwitchColor {
    Red,
    Green,
    Blue
};

fn main() -> i32 {
    let color: SwitchColor = SwitchColor::Green;
    var text: str8 = "unset";

    switch color {
        case SwitchColor::Red: {
            text = "red";
        }
        case SwitchColor::Green: {
            text = "green";
        }
        default: {
            text = "other";
        }
    }

    println!("{}", text);
    return 0;
}
```

Supported practical case-value forms include:
- integer and floating-point literals
- `str8` string literals and variables
- `str16` variables
- booleans
- enum values such as `SwitchColor::Green`
- identifiers, function calls, casts, and comparison-capable expressions

Notes:
- `switch` evaluates its subject expression once.
- `default` is optional.
- `case` values use the direct syntax `case value: { ... }`.
- The current implementation lowers `switch` into an equivalent `if` / `else if`
  chain, so matching relies on the existing `==` support for the compared type.

### Exceptions: `throw` and `try/catch`

MLang supports stack-unwinding exceptions with an explicit payload type from
`std::exceptions`.

## Functional Pipelines

### Functional Programming Subset

MLang already supports a practical Haskell/OCaml-style subset inside normal
MLang code:

- immutable `let` bindings for pure intermediate values
- pipe operator `|>` for left-to-right function composition
- closures, including typed parameter closures such as `|x: i32| { ... }`
- algebraic-data-type style `option<T>` and `result<T, E>`
- `match` expressions over enums, `option`, `result`, and literals
- tuple types and tuple literals
- fold expressions over lists

#### Pipe Operator: `|>` {#pipe_operator}

MLang supports a functional pipe operator that forwards the value on the left
as the first argument of the function on the right.

Examples:

```mla
fn add1(x: i32) -> i32 { return x + 1; }
fn mul2(x: i32) -> i32 { return x * 2; }
fn add(x: i32, y: i32) -> i32 { return x + y; }

fn main() -> i32 {
    let value: i32 = 5 |> add1() |> mul2() |> add(3);
    println!("{}", value); // 15
    return 0;
}
```

Current supported target forms:
- `value |> f`
- `value |> f()`
- `value |> mod::f(a, b)`

Lowering rules:
- `x |> f` becomes `f(x)`
- `x |> f()` becomes `f(x)`
- `x |> f(a, b)` becomes `f(x, a, b)`

The operator is left-associative, so chained pipelines evaluate left to right.

This is intended for ML-style left-to-right composition inside ordinary MLang
code without introducing a separate runtime abstraction.

Example:

```mla
fn choose(flag: bool) -> option<i32> {
    if flag {
        return Some<i32>(42);
    }
    return None<i32>();
}

fn main() -> i32 {
    let values: list<i32> = [1, 2, 3, 4];
    let total: i32 = (... + values);

    let maybe_value: option<i32> = choose(true);
    let answer: i32 = match maybe_value {
        Some(v) => v,
        None => 0
    };

    var boosted: i32 = total;
    let add_answer = |x: i32| {
        boosted += x;
    };
    add_answer(answer);

    println!("answer={} boosted={}", answer, boosted);
    return 0;
}
```

See also:
- `examples/pipe_operator_demo.mla`
- `examples/functional_option_result_demo.mla`
- `examples/functional_closure_fold_demo.mla`
- `examples/lambda_fold_patterns.mla`
- `examples/lambda_fold_advanced.mla`

Example:

```mla
mod std::exceptions;
use std::exceptions::*;

#[inline(never)]
fn parse_number(text: str8) -> i32 {
    if text == "42" {
        return 42;
    }
    throw with_line("ParseError", "expected 42", 12);
}

fn main() -> i32 {
    try {
        let value: i32 = parse_number("x");
        println!("value={}", value);
    } catch e: Exception {
        println!("caught {} at {}: {}", e.type_name, e.source_line, e.message);
    }
    return 0;
}
```

Notes:
- `throw expr;` transfers control to the nearest enclosing `catch`.
- `catch e: Exception { ... }` binds the thrown exception payload for the
  handler body.
- Exceptions propagate across nested function calls until a matching `catch`
  is found.
- Scope-owned values are cleaned up during exception unwinding before control
  enters the handler.
- Uncaught exceptions terminate the program after printing the exception type,
  message, and source line when available.

## Assembly and Function Semantics

### Inline Assembly: `asm`

MLang supports expression-style inline assembly lowered directly to LLVM inline
asm, plus architecture-qualified assembly emitted at module scope.

Supported source forms:
- `asm(T, "template", operands...)`
- `asm volatile(T, "template", operands...)`
- `asm x86(T, "template", operands...)`
- `asm x64(T, "template", operands...)`
- `asm aarch64(T, "template", operands...)`
- `asm volatile x86(...)`, `asm volatile x64(...)`,
  `asm volatile aarch64(...)`
- `asm x86("module assembly");` at module scope
- `asm x64("module assembly");` at module scope
- `asm aarch64("module assembly");` at module scope

Examples:

```mla
fn main() -> i32 {
    let value: i64 = 41;
    let one: i64 = 1;
    let sum: i64 = asm x64(i64, "addq $2, $0", value, one);
    asm volatile x64(void, "");
    if sum == 42 {
        return 0;
    }
    return 1;
}
```

Module assembly defines labels, sections, and entry code without a generated
MLang function wrapper. Multiline strings can contain the assembly directly:

```mla
asm x86(".code16
.section .boot,\"ax\",@progbits
.globl _start
_start:
    cli
    hlt
");
```

```mla
fn main() -> i32 {
    let base: i64 = 40;
    let delta: i64 = 2;
    let sum: i64 = asm aarch64(i64, "add $0, $1, $2", base, delta);
    asm volatile aarch64(void, "yield");
    if sum == 42 {
        return 0;
    }
    return 1;
}
```

Constraints:
- The result type is explicit in source; use `void` for side-effect-only asm.
- Inline asm currently supports only integer, pointer, or `void` result types.
- Operands currently support only integer and pointer values.
- Without explicit constraints, non-`void` inline asm must have at least one operand.
- Without explicit constraints, the first operand must have the same type as the
  declared result type. It is used as the tied input/output register.
- `asm volatile(...)` is required when side effects must not be optimized away.
- Arch-qualified forms require a matching compilation target selected with
  `--target-arch x86`, `--target-arch x64`, or `--target-arch aarch64`.
- The compiler reports an error if the inline asm architecture qualifier does
  not match the active target architecture.
- Module assembly is allowed only at top level, always requires an architecture
  qualifier, and has no operands or result type.

Explicit LLVM register constraints can follow a colon inside the assembly call.
This form requires `unsafe` and supports a scalar output, register inputs, tied
inputs, and clobbers. Indirect memory operands and label operands are rejected.
An explicit output constraint can produce a result without a seed operand:

```mla
fn counter() -> u64 {
    unsafe {
        return asm volatile aarch64(u64, "mrs $0, cntpct_el0" : "=r");
    }
}

fn host_exit(block: ptr<u64>) -> void {
    unsafe {
        asm volatile aarch64(void, "hlt #0xf000", 24u64, block : "{x0},{x1},~{memory}");
    }
}
```

All `asm volatile` blocks now include a compiler memory clobber. This prevents
ordinary memory accesses from moving across a device barrier such as `dmb sy`.
The instruction itself must still provide the required hardware ordering.

### Embedded Hardware Primitives

The following builtins lower directly to LLVM and require `unsafe`:

- `ptr_from_address<T>(address)` constructs a typed raw pointer from a
  pointer-width integer (`u64`/`i64` on 64-bit targets, `u32`/`i32` on 32-bit targets).
- `ptr_address(pointer)` returns the pointer-width unsigned integer address.
- `volatile_load(pointer)` reads an `i8/u8`, `i16/u16`, `i32/u32`, or `i64/u64`.
- `volatile_store(pointer, value)` writes the matching integer type. Untyped
  integer literals use the pointee type as their context.
- `compiler_barrier()` prevents compiler reordering of memory accesses. It emits
  no CPU fence; use architecture-specific assembly for device ordering.

Volatile accesses retain known shared/exclusive borrow permissions and null
checks. They use the natural alignment of the integer type; callers must supply
valid, suitably aligned device or DMA addresses. Volatile is not atomic and does
not synchronize threads. Address/integer conversions deliberately expose raw
addresses: the caller is responsible for lifetime and access permissions when
reconstructing a pointer. No heap allocation or runtime helper implements these
operations.

`#[align(N)]` on a local `var`/`let` or global `var` requests at least `N` bytes of
storage alignment. `N` must be a nonzero power of two no greater than `2^29`.
The annotation does not change the type's size, field offsets, or element stride.
Use separate aligned globals for separately aligned DMA rings/buffers:

```mla
#[align(16)] var descriptors: fixedarray<u64, 8>;

fn uart_status() -> u32 {
    unsafe {
        let status: ptr<u32> = ptr_from_address<u32>(150994968u64);
        return volatile_load(status);
    }
}
```

Reference examples in the repository:
- `examples/inline_asm_x64_demo.mla`
- `examples/inline_asm_aarch64_demo.mla`
- `examples/inline_asm_x64_hello_demo.mla`
- `examples/inline_asm_aarch64_hello_demo.mla`
- `examples/inline_asm_x64_data_hello_demo.mla`
- `examples/inline_asm_aarch64_data_hello_demo.mla`
- `examples/qemu_x86_bootloader/boot.mla`

### `main` Return Type Defaulting

Both forms are supported:

```mla
fn main() {
    println!("hello");
}
```

```mla
fn main() -> i32 {
    return 0;
}
```

`fn main() { ... }` defaults to `-> i32` and returns `0` if no explicit return
is provided.

### Function Return Type Inference

Non-extern functions can omit `-> Type`, and the compiler infers the return
type from `return` expressions.

```mla
fn some() {
    return 1;         // inferred as i32
}

fn name() {
    return "alice";   // inferred as str8
}
```

If no value is returned, the function is inferred as `void`.
If return forms conflict (for example both `return;` and `return value;`) or
types cannot be inferred consistently, the compiler emits an error and asks for
an explicit return type.

## Lambda + Fold Expressions

Callable closure values can be written with Rust-like function types. The
parameter and result types are explicit, and the value can be accepted as a
function parameter or declared as a local:

```mla
fn invoke(callback: fn(i32) -> void, value: i32) -> void {
    callback(value);
}

fn main() -> i32 {
    let report = |value: i32| { print(value); };
    invoke(report, 42);
    return 0;
}
```

When a local has an explicit callable type, omitted closure parameter types
are inferred from that signature, both on initialization and on assignment:

```mla
let add_one: fn(i32) -> i32 = |value| { return value + 1; };
```

The same contextual parameter and result typing applies when an inline closure
is passed directly to a function with a concrete callback signature.

The callable result type also provides context for the closure’s returned
expression (including numeric conversions). Replacing a mutable callable with
an inline closure checks its signature and capture lifetimes; it cannot borrow
a local that will go out of scope before the callable.

Use a type alias when a callback signature is shared by several functions:

```mla
alias IntMapper = fn(i32) -> i32;

fn apply(mapper: IntMapper, value: i32) -> i32 {
    return mapper(value);
}
```

An ordinary named function with a matching signature can also be passed
directly as a callback. The compiler adapts it to the closure calling
convention; overloaded names must have one unambiguous match:

```mla
fn square(value: i32) -> i32 { return value * value; }
fn apply(mapper: IntMapper, value: i32) -> i32 {
    return mapper(value);
}

fn main() -> i32 {
    return apply(square, 8);
}
```

Generic functions can also accept and invoke a named function item as a
callable parameter. The other arguments infer its concrete signature, which
lets an overloaded function item be selected after generic type substitution:

```mla
generic<T> fn apply(mapper: fn(T) -> T, value: T) -> T {
    return mapper(value);
}

fn main() -> i32 {
    return apply(square, 8); // selects square(i64) for the inferred T
}
```

This also supports captureless inline lambdas and bound lambdas with explicitly
typed parameters:

```mla
fn main() -> i32 {
    var offset: i64 = 3;
    let inline_result = apply(|value| { return value + offset; }, 8);
    let square = |value: i64| { return value * value; };
    return inline_result + apply(square, 8);
}
```

For generic callbacks, other arguments can supply the type of an unannotated
lambda parameter; the callback result can then infer a separate generic result
type. If the input type cannot be determined from the call, annotate it
explicitly. An inline lambda may borrow local captures for the call, but the
callback parameter must be proven not to escape: the callee may invoke it
directly, but may not store or return it. The captured variable also cannot be
passed by reference elsewhere in the same call.

Generic callbacks can infer their result type from the closure body, including
returns nested in conditional branches:

```mla
generic<T> fn provide(make: fn() -> T) -> T { return make(); }
let result = provide(|| {
    if (condition) { return 7; }
    return 9;
});
```

When another argument determines a generic callback's input type, an
unannotated closure can also infer a result from chained struct fields such as
`item.point.x`, including fields whose types come from generic structs. Indexing
a list or map, methods with known signatures (including user-defined methods
on structs), tuple projections such as `value.0`, and basic unary operators
are also supported in inferred results.
List and array-fill literals infer their element type from the closure
parameters. Ternary expressions are supported when both branches have the same
type, and `match` expressions when every arm has the same result type.
The inferred result may also be returned through a local binding inside the
closure body, including one declared in a nested block (for example,
`let result = value * value; return result;`).

An unambiguous named function also infers its callable type in a local. If the
name is overloaded, add an explicit function type to select its signature:

```mla
let square_fn = square;
var selected: IntMapper = square;
selected = square_fn;
```

Non-borrowing closures can also be returned and then invoked through a typed
local:

```mla
fn make_reader() -> fn() -> i32 {
    let read = || { return 17; };
    return read;
}

fn main() -> i32 {
    let read = make_reader();
    return read();
}
```

A runtime closure may also take a function-typed parameter and invoke it:

```mla
fn invoke(callback: fn() -> i32) -> i32 {
    let wrapper: fn(fn() -> i32) -> i32 = |callable| {
        return callable();
    };
    return wrapper(callback);
}
```

When a function returns a callable type, a local initialized from that call
inherits the callable signature, so repeating the annotation is optional for
both `let` and `var`.

A function can also return a named function as a callable value. When that
name is overloaded, the declared return signature selects the matching
overload:

```mla
fn square(value: i32) -> i32 { return value * value; }
fn square(value: i64) -> i64 { return value * value; }

fn get_square() -> fn(i32) -> i32 {
    return square;
}

fn main() -> i32 {
    return get_square()(8);
}
```

A mutable callable local can be reassigned from another compatible callable
value and then invoked through the same signature:

```mla
var transform = make_incrementer();
transform = make_doubler();
let result = transform(9);
```

Use `fn() -> Result` for zero-argument callables and `fn(Args...) -> Result`
for other signatures. Function-typed parameters use the closure code/environment
representation. Because Mlang does not yet have a no-escape parameter
annotation, passing a closure that borrows local variables across a function
boundary is conservatively rejected. Returning a locally borrowed closure is
also rejected; non-borrowing closures can be returned when the compiler can
prove their capture environment safe. A borrowed closure may be passed to a
function-typed parameter when the compiler can prove the callee only invokes
or ignores that parameter; storing it, returning it, forwarding it, or passing
it to an opaque/external function is rejected. This no-escape analysis is
intentionally conservative. The current proof recognizes direct invocations
including calls nested inside unary, binary, ternary, cast, or `try` expressions,
in straight-line code, nested blocks, `if`/`else` branches, `while`/`for` loops,
`try`/`catch` blocks, and print/assert expressions; other statement forms
remain rejected until they can be analyzed safely.

Inline typed lambda (captures outer variables, callable via bound name):

```mla
var total: i32 = 0;
var add = |x: i32| {
    total += x;
};
add(5);
```

Fold expressions over list values (C++-style shape):

```mla
let xs: list<i32> = [1, 2, 3];
let sum: i32 = (... + xs);   // left fold
let mul: i32 = (xs * ...);   // right fold

let bs: list<bool> = [true, false];
let all_true: bool = (... && bs);
let any_true: bool = (... || bs);
```

Generic functions can also declare a trailing type and value parameter pack.
The pack is expanded at compile time, so its arguments may have different
types. A right fold can invoke the same expression once for every argument:

```mla
generic<Args...>
fn release_all(args: Args...) -> void {
    (args.release(), ...);
}

release_all(session, project);
```

Use `is_constructible<T>(value)` in a boolean fold to validate every pack
element with `static_assert!`. The comma fold preserves argument order:

```mla
generic<T, Args...>
fn push_back_vec(values: &mut list<T>, args: Args...) -> void {
    static_assert!((is_constructible<T>(args) && ...));
    (values.push(args), ...);
}
```

The type pack and value pack must both be last. Parameter-pack folds support
`+`, `*`, `&&`, `||`, and comma. Existing list folds remain runtime folds over
one homogeneous `list<T>` value.

Mutable lists can append another compatible `list<T>`, `array<T, N>`, or
literal/fill list source:

```mla
var values: list<i32> = [1];
values.extend([2, 3]);

let fixed_more: array<i32, 2> = {4, 5};
values.extend(fixed_more);
```

Mutable maps can append entries from another compatible `map<K, V>` or a map
literal. Keys and values must match the destination map types:

```mla
alias Labels<K, V> = map<K, V>;

var labels: Labels<i32, str8> = {1: "one"};
let more: map<i32, str8> = {2: "two"};
labels.extend(more);
labels.extend({3: "three"});
```

Fixed-capacity arrays use `array<T, N>`. They use the same list-compatible
runtime operations, but literal and fill initializers are checked against `N` at
compile time:

```mla
let fixed: array<i32, 6> = {1, 3, 4, 5, 6, 7};
var scratch: array<i32, 6> = {};
scratch.push(10);
scratch.push(20);
scratch.extend(vec![30, 40]);
scratch.fill(1);

// Compile-time error: initializer has 4 elements but capacity is 3.
let too_many: array<i32, 3> = {1, 2, 3, 4};
```

Array growth is checked before writing. When the compiler can prove the current
length and source length, `push` and `extend` overflow is a compile-time error.
Unknown runtime-sized sources keep the runtime capacity guard. `fill(value)`
sets the array length to exactly `N`.

`extend` copies the source elements into the destination container. For maps,
it copies key/value entries. The element type may itself be a container, for
example `list<array<i32, 4>>`, `array<list<i32>, N>`, or
`list<map<str8, i32>>`.

Indexing is checked too. Constant indexes that are known to be out of bounds are
compile-time errors, while dynamic indexes keep a runtime bounds guard before
loading.

Mutable lists and fixed arrays also support indexed writes. The binding must
be declared with `var`, or the function parameter must be `&mut`; a `let`
binding and an immutable `&list<T>` parameter remain read-only:

```mla
var values: list<i32> = [1, 2, 3];
values[1] = 20;

fn overwrite_first(values: &mut list<i32>) {
    values[0] = values[1];
}
```

Use `multiarray<T, D1, ..., DN>` for one or more fixed dimensions. It expands
to nested fixed-capacity arrays, so every initializer level is checked against
its declared extent:

```mla
let matrix: multiarray<i32, 3, 3> = {
    {1, 2, 3},
    {4, 5, 6},
    {7, 8, 9}
};
let value: i32 = matrix[2][2];
```

`multiarray` does not permit indexed writes. For runtime mutation, declare a
`var` with the `mutmultiarray` type:

```mla
var matrix: mutmultiarray<i32, 2, 2> = {{1, 2}, {3, 4}};
matrix[0][1] = 42;
matrix[1][0] += 10;

var row: i32 = 1;
let value: i32 = matrix.get(row, 0).unwrap();
```

Every read and write retains bounds checks for each index. A constant invalid
index is diagnosed at compile time, while a dynamic invalid `[]` index aborts
at runtime. For recoverable access, `mutmultiarray.get(i1, ..., iN)` returns an
`option<T>` instead: `is_some()` and `is_none()` inspect it without panicking,
and `unwrap()` returns the element or reports its source location and aborts
when the index was out of bounds. The number of indexes passed to `get` must
match the number of dimensions. Declaring a `mutmultiarray` with `let` does not
make the binding mutable.

Import `std::matrix` to use numeric methods on these fixed shapes. `sum`,
element-wise `add`/`subtract`/`hadamard`, and scalar `offset`/`scale` support
one or more dimensions. `matmul` (also named `multiply`) accepts compatible 2D
matrices, including rectangular shapes, while `transpose` swaps rows and
columns. Square `f32`/`f64` matrices additionally support `determinant` and
`inverse`. Real symmetric matrices support ascending `eigenvalues` and a
column-oriented `eigenvectors` result. Mutable `_assign` forms require a `var
mutmultiarray`. See [`std::matrix`](stdlib/std_matrix.md).

Supported fold operators:
- `+`
- `*`
- `&&`
- `||`
- `,` for parameter packs

### Lambda/Fold Examples

Reference examples in the repository:
- `examples/lambda_fold_demo.mla`
- `examples/lambda_fold_patterns.mla`
- `examples/lambda_fold_advanced.mla`

These demonstrate:
- typed inline lambdas with captures and arguments
- nested lambdas over computed data
- left/right folds over numeric and boolean lists
- empty-list identity behavior for folds

## Data Layout, Builders, and Properties

### `bit` and `size_of`

MLang provides a builtin `bit` type for logical `0` / `1` values:

```mla
var state: bit = 0;
state = 1;
state = bit(0);
```

`bit` is useful for flags stored in structs and other low-level state. For
readable aliases you can wrap the two values in helpers such as
`std::bits::ON()` and `std::bits::OFF()`.

The builtin `size_of(...)` returns byte sizes as `i64`:

```mla
println!("bit={} bool={} header={}",
         size_of(bit), size_of(bool), size_of(list<bool>));
```

Supported forms:
- `size_of(Type)`
- `size_of(expr)`

For `array<T, N>`, `size_of` returns fixed storage bytes: `N * size_of(T)`.

When the size can be resolved at compile time, `size_of` can also be used
inside `static_assert!`:

```mla
let view: Span<i32> = [1, 2, 3];
static_assert!(size_of(view) == size_of(list<i32>));
static_assert!(size_of(array<i32, 6>) == 24);
```

Important distinction:
- `list<bool>` is a normal list container with ordinary element storage
- `std::bitset::BitSet` stores values densely at one bit per entry

### Builder Syntax (`add<T>(...)` and clause keys) {#builder_syntax}

MLang has a declarative builder syntax for constructing object trees that
serialize well (for example to JSON via `{:json}` / `{:#json}`). A builder
expression starts with `add<T>()` and chains clauses using the `|`
pipe operator. Every type name used in the expression must be declared
first — the compiler enforces that the "functional-looking" types in a
builder are real types with real fields.

#### Forms

- `add<T>()` — starts a builder producing a value of container type `T`.
- `Name{value}` — a clause that sets a single typed field. `Name` is either
  a full `struct Name { ... }` declaration with exactly one field (the field
  is conventionally called `value`), or a compact `field Name: Type;`
  declaration (see below).
- `add<Child>(clause, clause, ...)` — a nested builder that becomes a child
  field in the enclosing object. The child field's name is derived from its
  `Name{"..."}` clause when present, otherwise from the lowercased child
  type hint.

All three are chained together with `|`:

```mla
add<Outer>()
    | ClauseA{valueA}
    | add<Inner>(ClauseB{valueB})
```

#### Declaring Clause Types

**Option A — full `struct` declaration** (explicit, works for any number of
fields):

```mla
struct Method   { var value: str8; };
struct Url      { var value: str8; };
struct Priority { var value: i32;  };
```

**Option B — `field` keyword** (compact, desugars to a single-field struct
named `value`):

```mla
field Method:   str8;
field Url:      str8;
field Priority: i32;
```

`field Foo: T;` is exactly equivalent to
`struct Foo { var value: T; };` with `#[derive(Debug)]` applied. Use `pub
field Foo: T;` to export the desugared struct.

#### Value Types

Builder clause values are not limited to strings. The compiler checks the
supplied value against the clause's declared field type. The following are
supported:

- Strings (`str8` / `str16`).
- All integer widths (`i8`..`i64`, `u8`..`u64`).
- Floats (`f32`, `f64`).
- Declared structs — e.g. passing an `add<Inner>(...)` or a struct literal
  to a clause whose field type is a declared struct.

Numeric literals widen across integer widths (`i64` literal → `i32` field
is accepted), and string literals widen across string encodings.

#### Worked Example — Full `struct` Form

```mla
struct Method   { var value: str8; };
struct Url      { var value: str8; };
struct Name     { var value: str8; };
struct Value    { var value: str8; };
struct Text     { var value: str8; };
struct Priority { var value: i32;  };

struct Header { var name: str8; var value: str8; };
struct Body   { var text: str8; };
struct HttpRequest {
    var method:   str8;
    var url:      str8;
    var body:     Body;
    var priority: i32;
};

fn main() -> i32 {
    let request = add<HttpRequest>()
        | Method{"POST"}
        | Url{"https://api.example.com/v1/messages"}
        | Priority{7}
        | add<Body>(Text{"hello"})
        | add<Header>(Name{"Authorization"}, Value{"Bearer token-123"})
        | add<Header>(Name{"ContentType"}, Value{"application/json"});

    println!("{:#json}", request);
    return 0;
}
```

See @ref examples/builder_object_json_demo.mla "builder_object_json_demo.mla"
for the complete runnable program.

#### Worked Example — `field` Form

```mla
field Id:       i32;
field Customer: str8;
field Notes:    str8;
field Name:     str8;
field Price:    f64;
field Quantity: i32;

struct LineItem {
    var name:     str8;
    var price:    f64;
    var quantity: i32;
};

struct Order {
    var id:       i32;
    var customer: str8;
    var notes:    str8;
    var items:    list<LineItem>;
};

fn main() -> i32 {
    let order = add<Order>()
        | Id{1001}
        | Customer{"Alice"}
        | Notes{"gift wrap"}
        | add<LineItem>(Name{"widget"}, Price{9.99},  Quantity{2})
        | add<LineItem>(Name{"gizmo"},  Price{19.95}, Quantity{1});

    println!("{:#json}", order);
    return 0;
}
```

See @ref examples/builder_object_field_demo.mla
"builder_object_field_demo.mla".

#### Builder Diagnostics

The compiler rejects ill-formed builders at parse time. Common mistakes:

- `add<Undeclared>()` — `struct Undeclared` has not been declared yet
  (MLANG-E1014).
- `Method{42}` when `field Method: str8;` — value type mismatch
  (MLANG-E1014 — `"builder clause 'Method' expects value of type 'str8'
  but got 'i64'"`).
- `struct TwoFields { var a: str8; var b: str8; };` followed by
  `TwoFields{"x"}` — clause structs must have exactly one field
  (MLANG-E1014).
- `add<T>` without the `<T>` — missing type argument (MLANG-E1015).

Because validation is parse-order sensitive, **put type declarations above
the builder expressions that reference them** (typically at the top of the
file).

#### Nested-Sibling Name Collisions

Each nested `add<Child>(...)` becomes a field in its parent. The field name
is taken from the child's `Name{"..."}` clause, falling back to the
lowercased child type hint. Two siblings of the same type therefore need
distinct `Name{...}` clauses, otherwise parsing fails with MLANG-E1010
(`"duplicate or conflicting field path"`). In the HTTP example, the two
`add<Header>` siblings are distinguished by `Name{"Authorization"}` vs.
`Name{"ContentType"}`.

### Property Fields (`@property`) {#property_fields}

Struct fields may be annotated with `@property` to synthesize getter/setter
methods and optionally constrain direct backing-field access.

Examples:

```mla
struct Device {
    @property(hidden) var value: i32;
};
```

```mla
struct Base {
    @property(protected) var value: i32;
};

struct Child : Base {
    fn read(self: Child) -> i32 {
        return self.value;
    }
};
```

See @ref language_attributes "@property(...)" in the attributes guide for the
full option list: `atomic`, `mutex`, `recursive`, `hidden`, and `protected`.

If the enclosing struct also uses `#[derive(Json)]`, property-backed fields are
serialized as normal object fields and a sibling `@property` metadata subtree
is emitted to describe the active property options (`hidden`, `protected`,
`atomic`, `mutex`, `recursive`).

## See Also

- [Quick Guide](quick_guide.md)
- [New Features Guide](new_features.md)
- [Language Attributes](language_attributes.md)
- [Language Built-ins](language_builtins.md)
- [Compiler Diagnostics](compiler_diagnostics.md)
