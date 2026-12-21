# MLang 0.4.8

MLang 0.4.8 adds software-defined radio primitives to the standard library,
scientific-notation literals and floating-point formatting, and fixes compiler,
test runner, and formatter regressions discovered during radio development.

## Standard library

- Add [`std::radio`](docs/stdlib/std_radio.md), adapted from mlavaisala, for
  block-oriented complex I/Q processing, unsigned 8-bit I/Q conversion, power
  measurement, frequency mixing, FM demodulation, and AM envelope detection.
- Include FIR low-pass filtering and integer decimation, Butterworth biquad
  filters, in-place FFT, and averaged-spectrum carrier detection with SNR and
  noise-density estimates. Streaming processing is allocation-free after
  workspace creation.
- Add `std::strbuf::fixed(value, digits)` for fixed-decimal numbers,
  `std::date::utc_iso_ms(epoch_ns)` for UTC timestamps with millisecond
  precision, and `std::json::json_bool(value)` for JSON boolean literals.

## Language and compiler

- Support scientific-notation literals for `f32` and `f64`, such as `1e-20`,
  `1.25E+2f`, and `9.0e15`. Preserve full double precision when parsing `f64`.
- Support fixed decimal precision, scientific notation, significant digits,
  field widths, and named runtime precision in `format!` and the print macros.
- Preserve unsigned integer values in floating-point casts and scalar
  conversions, including `f32(255u8) == 255.0f`.
- Resolve raw pointer and string overloads using their source-level types,
  so C `free(ptr<void>)` can coexist with `std::strbuf::free(str8)`.

## Testing and tooling

- Mark a test as failed when a non-fatal `expect_*` assertion records a failure,
  while continuing execution and isolating expectation counters between tests.
  Include fixture setup and teardown in the final test result.
- Preserve strings containing escaped braces, scientific exponent signs, unary
  minus, shift operators (`<<`, `>>`, `<<=`, `>>=`), and nested generic
  delimiters in `mlang-format`.
- Add synthetic radio, floating-point, test outcome, and formatter regression
  coverage. Correct the generated wiki page names for flat multimaps and
  multisets, and add the MLang release skill.

## Migration notes

- Tests that intentionally exercise failing `expect_*` assertions should inspect
  their recorded failures and call `std::testing::reset()` afterward.
- Direct unsigned-to-floating-point casts and floating-point precision format
  specifiers can replace numeric conversion and formatting workarounds.

# MLang 0.4.7

MLang 0.4.7 adds USB and Bluetooth Low Energy connectivity to the standard
library, and publishes the GitHub wiki automatically with every release.

## Standard library

- Add [`std::usb`](docs/stdlib/std_usb.md): USB device discovery, interface
  claiming and release, and binary control, bulk, and interrupt transfers
  through the libusb 1.0 runtime, which is loaded when scanning.
- Add [`std::bluetooth`](docs/stdlib/std_bluetooth.md): BLE central scanning,
  GATT service and characteristic discovery, binary reads and writes, and
  bounded notification and indication polling. It uses CoreBluetooth on macOS
  and BlueZ over the system D-Bus on Linux; other platforms report an
  unavailable backend.
- Executables embed an `NSBluetoothAlwaysUsageDescription` on macOS so
  command-line tools can request Bluetooth access.
- Add the `std_usb_demo.mla` and `std_bluetooth_demo.mla` examples.

## Licensing

- Document libusb (LGPL-2.1-or-later) and GLib (LGPL-2.1-or-later) in
  `THIRD_PARTY_NOTICES.md` and ship their license texts. Both are loaded as
  replaceable shared libraries at runtime and are not bundled.

## Build and tooling

- Test Linux USB transfers against a mock libusb, and BlueZ lifecycle, timeouts,
  shared connections, and notification buffering, in CI.
- The release workflow publishes the GitHub wiki after uploading the release
  assets, and `scripts/publish_wiki.sh` publishes it by hand.
- Update the CI actions to their Node.js 24 versions.

## Runtime requirements

- `std::usb` needs the libusb 1.0 runtime: `brew install libusb` on macOS, or
  `libusb-1.0-0` on Debian/Ubuntu with suitable device permissions.
- `std::bluetooth` on Linux needs a running BlueZ daemon, D-Bus, and the GLib
  runtime. On macOS, allow Bluetooth access for the host application.

# MLang 0.4.6

MLang 0.4.6 adds compile-time `ceval` functions and `cinit` storage, removes the
GPL-licensed reverb, and ships license notices for the third-party code in its
packages.

## Licensing

- Remove `dsp::reverb`, which was derived from the GPL-3.0 MVerb. Use the
  independent `dsp::reverb2` instead.
- Include notices and license texts for LLVM, xxHash, and RapidJSON in the
  release archives and the macOS installer.

## Language

- Add `ceval` immediate functions: calls automatically evaluate at compile time,
  and runtime arguments and runtime function values are rejected.
- Add `cinit` mutable globals/local statics with required static initialization;
  local statics use constant data without a first-call initialization guard.
  Include compiler/editor documentation and runnable `ceval_demo.mla` and
  `cinit_demo.mla` examples.
- Add a dedicated `fixedarray` guide and the runnable `fixedarray_demo.mla`.

## Editor tooling

- Resolve typed integer literal suffixes (such as `13u32`, `0xFFu32`, and
  `0b101u8`) to builtin type hover and definition documentation.
- Resolve primitive casts and type annotations to the MLang builtin reference
  from external workspaces, before native C header navigation.
- Resolve imported functions and module navigation using `module_paths` from
  workspace or build-directory `mlang_commands.json` databases, including
  nested firmware source trees and unopened imported modules.
- Document embedded pointer/memory built-ins in the built-in reference and expose
  their hover text and completion metadata in the language server. Keep ordinary
  same-line helper calls and user declarations resolving to their source.

## Build

- Discover GoogleTest cases during the build so packaged build trees can run
  CTest on a separate CI runner without the builder's CMake installation.

## Migration notes

- Replace `dsp::reverb` with `dsp::reverb2`, `Reverb` with `Reverb2`,
  `ReverbType` with `Reverb2Type`, and `StereoFrame` with `Reverb2Frame`. The
  reverb types have the same names, but they sound different.
- `set_decay` and `set_predelay` are now `set_decay_seconds` and
  `set_predelay_ms`, which take seconds and milliseconds. `set_density` and
  `set_bandwidth` are now `set_diffusion` and `set_input_bandwidth`.

# MLang 0.4.5

MLang 0.4.5 adds allocation-free embedded programming features, generic
argument-pack forwarding, structured JSON logging, and LLVM toolchain fixes.

## Language and embedded programming

- Forward named generic argument packs with `args...` in function, method,
  and callable argument lists, including empty and heterogeneous packs.
- Preserve mutable-parameter writeback and infer generic return types when
  expanding nested variadic calls and folds.

- Preserve module globals used by imported functions, including aligned inline
  buffers, and emit shared storage once across transitive/diamond imports.

- Unsafe embedded hardware builtins for pointer/address conversion, volatile
  integer access, and compiler memory barriers. Storage declarations support
  `#[align(N)]` for static and local DMA buffers.
- Inline assembly accepts explicit LLVM register constraints and fixed-register
  operands; volatile assembly includes a compiler memory clobber.

- Constant-initialized structure globals, including nested defaults, UTF-8
  strings, and forward/cyclic references to other globals.
- `fixedarray<T, N>` provides inline, allocation-free value storage in locals,
  globals, and structure fields, with checked indexing and value returns.
- Typed raw pointer offsets, element distances, comparisons, and indexed access
  preserve borrow permissions and lifetime checks. Pointer arithmetic requires
  `unsafe`; strings support checked read-only byte/code-unit indexing.

## Standard library and examples

- Add `std::log::json` builders for heterogeneous, nested JSON records using
  typed `kv` fields and `json_object`. Compact and pretty output preserve
  field order, escape strings, and retain numeric and boolean types.
- Add runnable variadic logging, nested JSON logging, freestanding data, and
  AArch64 inline assembly examples, plus regression coverage and documentation.

## Build and compatibility fixes

- Select the IR-consuming Clang from the linked LLVM installation and reject
  mismatched cached tool versions during configuration. Linux CI explicitly
  selects LLVM/Clang 17 for both regular and AddressSanitizer builds.
- Validate inline assembly with the lowercase, Error-returning LLVM API
  supported by LLVM 15 and later, fixing Linux compiler builds.

## Migration notes

- Use `fixedarray<T, N>` for inline storage without heap allocation. Existing
  `array<T, N>` and list behavior is preserved.
- Pointer arithmetic and hardware access require `unsafe`; known borrow and
  lifetime restrictions remain enforced.
- This release provides language primitives for freestanding targets; hardware
  startup, linking, and runtime integration remain application responsibilities.

# MLang 0.4.4

- Let `build.sh --build-dir build --install` initialize its configuration on
  a clean checkout and continue through the build and installation.
- Build only `mlang-config` during bootstrap. Bootstrap confirmation prompts
  now default to Yes when Enter is pressed.
- Maintain the public version in the root `version.txt`, shared by CMake and
  the post-release version bump script. Builds reconfigure when it changes.
- Preserve the existing CMake generator when reusing a build directory.

# MLang 0.4.3

MLang 0.4.3 fixes ownership and borrowing issues found after 0.4.2 in
compiler-generated instance methods, TUI widgets, DSP delay processing, and
the single-producer/single-consumer queue.

## Fixes

- Register borrowed struct and generic struct parameters in instance methods
  so field and method access retains the correct type information.
- Preserve TUI table rows and groups, dialog and list storage, and menu items
  during read-only inspection and reconciliation. Table snapshots now copy
  nested rows, and menu path traversal copies nested items safely.
- Borrow list views while collecting target IDs instead of moving their
  underlying storage.
- Borrow StereoDelay state and ring buffers for read-only helpers and
  fractional reads, preserving buffers across repeated delay taps.
- Pass a mutable staged value to the native SPSC push operation under an
  explicit unsafe boundary; the native call copies the value before returning.

# MLang 0.4.2

MLang 0.4.2 adds concepts and structural requirements for generic code,
user-defined literal suffixes, and nested mutable references. It also includes
compiler fixes, editor support, and expanded documentation and CI coverage.

## Language and compiler

- Added named concepts, `std::concepts` predicates, generic parameter bounds,
  and constrained overload selection. Use `where` for boolean constraints and
  `req(...) { ... }` for unevaluated checks of expressions and types.
- Added user-defined suffixes for integer, floating-point, and string literals.
  Literal operators work in namespaces and imports and can be evaluated in
  compile-time expressions.
- Added nested mutable references such as `&mut &mut T` in local bindings and
  function calls, including generic functions.
- Added bitwise AND compound assignment (`&=`).
- Fixed a compiler crash when a struct contains an invalid or unresolved field
  type; the compiler now reports the type error before creating its layout.

## Tools and documentation

- Added concept and constraint completion, hover information, semantic tokens,
  and definition navigation in the language servers.
- Added runnable examples and reference material for constraints, literal
  suffixes, nested references, and the debugger.
- Added AddressSanitizer builds and tests on Linux and macOS CI.

## Migration notes

- Replace the former `requires` spelling with `where` for boolean constraints
  and nested predicates, or `req` for structural checks. The old spelling now
  produces `MLANG-E1020`.
- Nested mutable references cannot yet rebind borrowed reference slots through
  a function parameter; mutate the value reached by the reference instead.

# MLang 0.4.1

MLang 0.4.1 is a maintenance release that corrects compiler version reporting
and updates the release instructions and metadata to match the 0.4.1 release.

## Fixes

- Corrected fallback version strings used when the compiler and compiler API
  are built outside the standard CMake configuration.
- Updated release examples and artifact names to use `v0.4.1`.

# MLang 0.4.0

MLang 0.4.0 is a major language release centered on safer borrowing and
first-class callable values. The compiler now tracks how references and
pointer-like values flow through expressions, control flow, calls, closures,
and aggregate data, and reports conflicts before the program runs.

## Language and compiler

- Added local shared and exclusive borrow checking with `&value` and
  `&mut value`. Conflicting reads, writes, moves, and overlapping borrows are
  diagnosed; borrows normally end after their last use.
- Made borrow analysis field-sensitive and flow-sensitive. Disjoint struct
  fields and known constant indices can be borrowed independently, while
  possible aliases are checked conservatively across branches, `match`, loops,
  and early exits.
- Propagated borrow provenance through pointer aliases, helper and method
  calls, returned pointers, closures, and aggregates such as structs, tuples,
  lists, maps, and fixed arrays. This prevents a borrow from being hidden in a
  container or lost at a control-flow join.
- Added checks for partial moves and moved values, including cleanup-managed
  values and values stored in aggregate fields or indexed elements.
- Added callable function types with Rust-like syntax, such as
  `fn(i32) -> i32`, and callable type aliases. Compatible named functions and
  closures can be passed as callbacks, stored in typed locals, reassigned,
  returned when safe, and invoked through their callable value.
- Expanded closure support with typed and contextually inferred parameters and
  results, generic callbacks, runtime capture environments, and borrowed
  captures. The compiler checks that a borrowed closure cannot escape its
  captures when it can prove the callee's behavior.
- Added `std::copy(value)` for explicit value-copy requests where copying is
  supported. List copies allocate separate list storage and copy elements;
  this is shallow for pointer-like fields and does not introduce a general
  `Clone` mechanism.
- Updated `std::sync` output-pointer calls to use explicit mutable borrows and
  unsafe blocks where the C interface writes through pointers.

## Safety and current limitations

- Dereferencing raw pointers requires `unsafe`. Unsafe code does not override
  borrow facts the compiler already knows: writes through a pointer known to be
  a shared borrow are still rejected. Unknown raw pointers remain the unsafe
  caller's responsibility and are runtime-checked for null where applicable.
- Passing a closure that borrows local values across a function boundary is
  accepted only when the compiler proves that the callback does not escape.
  The proof is intentionally conservative; unrecognized control-flow or call
  patterns are rejected rather than assumed safe.
- Returning a locally borrowed closure, general closure copying, and explicit
  owned/move captures are not supported. Non-borrowing closures can be returned
  when their capture environment is proven safe.
- Borrow summaries for opaque or external pointer-taking functions are
  conservative because their implementation is unavailable to the compiler.
  Passing a local borrow to such a function requires an explicit `unsafe`
  boundary.

## Migration notes

- Use `&mut value` when a pointer is intended to mutate a value. Raw-pointer
  dereferences and calls that cross an opaque pointer boundary may need an
  `unsafe` block.
- Callable values can be declared with a signature such as
  `let map: fn(i32) -> i32 = |value| { return value + 1; };`. Overloaded named
  functions need an explicit callable type when the intended overload cannot
  be inferred.
- Use `Vec::new()` for an empty `Vec<T>`; a generic free-function call such as
  `new()` does not currently infer its type arguments at the call site.
