# MLang Documentation

MLang is a systems programming language built to combine the parts of C, C++,
and Rust that are most useful in practice into one language.

The project goal is straightforward:
- C-style directness and native interop
- C++-style zero-cost abstractions, templates/generics, and low-level control
- Rust-inspired safety features such as explicit ownership, `result`, `option`,
  `match`, bounds checks, and stronger compile-time diagnostics

This documentation is split into a small guided entry path and deeper reference
pages.

## Table of Contents

- [What MLang is](#what-mlang-is)
- [Start here](#start-here)
- [Quick links](#quick-links)
- [First example](#first-example)
- [C interop example](#c-interop-example)
- [Safety and modern features](#safety-and-modern-features)
- [Feature guide](#feature-guide)
  - [Core language](#core-language)
  - [Testing and benchmarking](#testing-and-benchmarking)
  - [Standard library](#standard-library)
  - [DSP library](#dsp-library)
  - [Practical examples](#practical-examples)
- [Design direction](#design-direction)
- [Contributing documentation](#contributing-documentation)
- [See also](#see-also)

## What MLang Is

MLang is intended for native programs, tooling, CLIs, servers, and experiments
where you want:
- direct access to C libraries and platform APIs
- predictable generated native code
- a practical standard library
- safer defaults than plain C/C++
- modern language features without giving up low-level control

Examples of supported language/runtime features include:
- structs, enums, generics, modules, and `alias` / `use type` aliases
- `option<T>`, `result<T, E>`, `match`, and functional pipe `|>`
- exceptions with `throw` and `try/catch`
- RAII-style scope cleanup
- `switch` / `case`
- `bit`, `size_of(Type)`, and `size_of(expr)`
- compile-time evaluation with `cexpr`, immediate functions with `ceval`, and
  guaranteed static initialization with `cinit`
- inline assembly
- `Vec`, `list<T>`, `span<T>`, `HashMap`, regex, JSON, IO, networking, threads
- direct C interop through `extern fn`

## Start Here

If you are new to MLang, read these pages in this order:

1. [Quick Guide](quick_guide.md)
2. [New Features Guide](new_features.md)
3. [Language Syntax](language_syntax.md)
4. [Language Attributes](language_attributes.md)
5. [Package Manager](package_manager.md)
6. [Registry Protocol v1](registry_protocol.md)
7. [Stdlib Module API](stdlib_mlang_api.md)
8. [DSP Library](dsp/index.md)
9. [Directory Demos](demos.md)

## Quick Links

- [Release Notes](../RELEASE_NOTES.md)
  Published release changes and migration notes, including MLang 0.4.6.

- [Quick Guide](quick_guide.md)
  A short introduction with small examples and “how do I write code in this
  language?” answers.
- [New Features Guide](new_features.md)
  Wiki-ready index of recently added language, safety, stdlib, package, and
  tooling features with links to examples and focused regression tests.
- [Immediate Functions](language_syntax.md#ceval-immediate-functions) and
  [Static Initialization](language_syntax.md#cinit-static-initialization)
  The 0.4.6 additions: `ceval` calls must evaluate at compile time;
  `cinit` initializes mutable globals and local statics as static data.
- [Inline Fixed-Size Arrays (fixedarray)](fixedarray.md)
  Exactly sized inline storage, value semantics, the difference from
  `array<T, N>`, and a standalone runnable example.
- [Language Syntax](language_syntax.md)
  Language features such as `switch`, exceptions, pipe syntax, inline asm,
  conditional regions, lambdas/folds, and `bit`/`size_of`.
- [Concepts and Structural Requirements](concepts.md)
  Named predicates, generic constraints, structural checks, and overload selection.
- [Language Attributes](language_attributes.md)
  Attribute syntax such as `#[test]`, `#[derive(Debug)]`,
  `#[derive(Json)]`, and `#[inline]`.
- [Language Built-ins](language_builtins.md)
  Compiler-provided collection methods, enum behavior, aliases, `bit`, and
  `size_of`.
- [Stdlib Module API](stdlib_mlang_api.md)
  Standard library index with each module split into its own topic page.
- [DSP Library](dsp/index.md)
  Filtering, convolution, FFT, interpolation, and real-time parameter ramps
  under the standalone `dsp` namespace.
- [Package Manager](package_manager.md)
  `mlang pkg` workflows, subcommands, manifest layout, and package build
  configuration keys.
- [mladbg Debugger](debugging.md)
  Build a debug executable, step through source, inspect variables and stack
  frames, set breakpoints and watchpoints, and use the LLDB-powered terminal UI.
- [Registry Protocol v1](registry_protocol.md)
  Registry index, archive, publishing, integrity, and trust requirements.
- [UML UI Generator Example](uml_ui_generator.md)
  TOML schema and sample files for the PNG UML example renderer.
- [Directory Demos](demos.md)
  Every multi-file project under `examples/<name>/`, with a short description
  and its build or run command.
- [Ownership Model Notes](ownership_model.h)
  Current ownership, move/copy rules, `std::copy` caveats, and closure status.

## First Example

```mla
fn main() -> i32 {
    let values: list<i32> = [1, 2, 3, 4];
    var total: i32 = 0;
    for v in values {
        total = total + v;
    }
    println!("total={}", total);
    return 0;
}
```

This shows the common MLang style:
- explicit primitive types such as `i32`
- `let` for immutable bindings and `var` for mutable state
- standard container support with `list<T>`
- normal native executable output

## C Interop Example

```mla
extern fn puts(text: str8) -> i32;

fn main() -> i32 {
    puts("hello from libc");
    return 0;
}
```

MLang is designed to interoperate with existing C APIs directly. For larger
examples, see the example programs in the repository such as:
- `examples/c_lib_file_io_demo.mla`
- `examples/c_lib_text_parse_demo.mla`

## Safety and Modern Features

MLang is not only a thin C wrapper. It also includes language features intended
to make low-level code safer and easier to reason about:

- `result<T, E>` and `option<T>`
- `match`
- bounds checks for strings and lists
- RAII-style cleanup on scope exit
- exceptions with cleanup-aware unwinding
- `static_assert!`
- packed `bit` fields in structs

For feature details and syntax examples, see:
- [Language Syntax](language_syntax.md)
- [Stdlib Module API](stdlib_mlang_api.md)

## Feature Guide

Use this section as a map into the existing documentation.

### Core Language

- [Language Syntax](language_syntax.md)
  Covers:
  - namespace blocks
  - `alias` / `use type`
  - `if`, `while`, guarded forms
  - `switch` / `case`
  - exceptions
  - functional pipe `|>`
  - inline assembly
  - conditional source regions
  - lambdas and folds
  - `bit` and `size_of`

### Testing and Benchmarking

- [Language Attributes](language_attributes.md)
  Covers:
  - `#[test]`
  - `#[fixture]` impl blocks with per-test `setup` / `teardown` hooks
  - `mlang bench`
  - `--filter` for running individual tests
  - `#[derive(Debug)]`
  - `#[derive(Json)]`
  - `#[inline]`, `#[inline(always)]`, `#[inline(never)]`
- Example files:
  - [`tests/test_sample.mla`](../../../tests/test_sample.mla) — unit test example
  - [`tests/fixture_tests.mla`](../../../tests/fixture_tests.mla) — `#[fixture]` impl with `setup` / `teardown`
  - [`tests/expect_call_tests.mla`](../../../tests/expect_call_tests.mla) — EXPECT_CALL-style mock cardinality and return queues
  - [`tests/bench_stdlib.mla`](../../../tests/bench_stdlib.mla) — benchmark example
  - [`tests/bench_simd.mla`](../../../tests/bench_simd.mla) — scalar vs `std::simd` benchmark pairs
  - [`tests/bench_simd_threads.mla`](../../../tests/bench_simd_threads.mla) — multi-threaded scalar vs `std::simd` benchmark pairs

### Standard Library

- [Stdlib Module API](stdlib_mlang_api.md)
  Includes documentation for:
  - strings and UTF helpers
  - IO and filesystem
  - JSON and JSON-RPC
  - math and algorithms
  - regex
  - process execution
  - networking
  - USB device connectivity ([`std::usb`](stdlib/std_usb.md))
  - Bluetooth Low Energy ([`std::bluetooth`](stdlib/std_bluetooth.md))
  - threading and synchronization
  - terminal truecolor image rendering (`std::image`)
  - CoreMIDI/JACK MIDI input and output (`std::midi`)
  - `Vec`, `BitSet`, `span`, `sed`, and more

### DSP Library

- [DSP Library](dsp/index.md)
  Includes `dsp::filter`, `dsp::convolution`, and `dsp::fft`, plus the
  CoreAudio real-time sweep example.

### Practical Examples

Relevant example files in the repository:
- [`examples/std_span_demo.mla`](../../../examples/std_span_demo.mla)
- [`examples/exceptions_try_catch_demo.mla`](../../../examples/exceptions_try_catch_demo.mla)
- [`examples/switch_demo.mla`](../../../examples/switch_demo.mla)
- [`examples/enum_string_hex_demo.mla`](../../../examples/enum_string_hex_demo.mla)
- [`examples/pipe_operator_demo.mla`](../../../examples/pipe_operator_demo.mla)
- [`examples/bit_packed_struct_demo.mla`](../../../examples/bit_packed_struct_demo.mla)
- [`examples/c_lib_file_io_demo.mla`](../../../examples/c_lib_file_io_demo.mla)
- [`examples/c_lib_text_parse_demo.mla`](../../../examples/c_lib_text_parse_demo.mla)
- [`examples/platform_inline_asm_demo.mla`](../../../examples/platform_inline_asm_demo.mla)
- [`examples/image_truecolor_demo.mla`](../../../examples/image_truecolor_demo.mla)
- [`tests/test_sample.mla`](../../../tests/test_sample.mla) — unit test example
- [`tests/bench_stdlib.mla`](../../../tests/bench_stdlib.mla) — benchmark example
- [`examples/mlang_attributes.mla`](../../../examples/mlang_attributes.mla) — `#[test]` and `#[derive(Debug)]` in one file
- [`examples/test_fixture_example.mla`](../../../examples/test_fixture_example.mla) — `#[fixture]` impl with per-test `setup` / `teardown`
- [`examples/testing_mock_example.mla`](../../../examples/testing_mock_example.mla) — mock-based testing with `std::testing`
- [`examples/expect_call_example.mla`](../../../examples/expect_call_example.mla) — EXPECT_CALL cardinality + programmed return values
- [`examples/uml_ui_generator`](../../../examples/uml_ui_generator) — TOML-driven UML PNG renderer example

## Design Direction

The “why” behind MLang is simple: it was created to combine the best parts of
C, C++, and Rust into one language.

In practical terms that means:
- staying close to native code and native tooling
- keeping C interop simple
- allowing low-level control where needed
- adding modern safety and ergonomics where they help most

The language is intentionally pragmatic rather than ideological.

## Contributing Documentation

Edit the original documentation sources, then regenerate `docs/wiki/` with
`python3 scripts/generate_github_wiki.py` from the repository root. Commit source
and generated changes together.

See the [wiki contributor workflow](../README.md#github-wiki-export) for Python
requirements, registering new pages, reviewing output, and publishing to the
separate GitHub Wiki repository.

## See Also

- [Quick Guide](quick_guide.md)
- [New Features Guide](new_features.md)
- [Language Syntax](language_syntax.md)
- [Language Attributes](language_attributes.md)
- [Package Manager](package_manager.md)
- [Registry Protocol v1](registry_protocol.md)
- [UML UI Generator Example](uml_ui_generator.md)
- [Directory Demos](demos.md)
- [Stdlib Module API](stdlib_mlang_api.md)
- root project `README.md` for build, test, and workflow commands
