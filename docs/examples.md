# Examples {#examples_page}

Curated MLang example programs shipped under `examples/`. The files listed
below have Doxygen headers and are grouped here so they live under their own
navigation tree instead of appearing alongside top-level stdlib documentation.

Run any example with:

```
mlang <path> -L ~/.local/lib/mlang -lmlang_std
```

(Add any extra flags the example's header documents.)

Multi-file projects, package manifests, helper-script applications, and other
subdirectory-based showcases are indexed separately in
[Directory-Based Demos](demos.md).

## Contents

- [Example pages](#example-pages)
- [Example programs](#example-programs)
  - [Compile-time functions and static initialization](#compile-time-functions-and-static-initialization)
  - [Inline fixed-size arrays (fixedarray)](#inline-fixed-size-arrays-fixedarray)
  - [Matrix operations](#matrix-operations)
  - [Bare metal and QEMU](#bare-metal-and-qemu)
  - [Route planning and genetic algorithms](#route-planning-and-genetic-algorithms)
  - [Package-manager dynamic library](#package-manager-dynamic-library)
  - [Package-manager static library](#package-manager-static-library)
  - [Package-manager path dependencies](#package-manager-path-dependencies)
  - [Package-manager build ergonomics](#package-manager-build-ergonomics)
  - [Package-manager ecosystem](#package-manager-ecosystem)
- [Focused regression examples](#focused-regression-examples)
- [Directory-based demos](demos.md)

## Example pages

- @subpage uml_ui_generator — TOML-driven UML diagram/UI generator example.

## Example programs

### Inline fixed-size arrays (fixedarray)

[fixedarray_demo.mla](../examples/fixedarray_demo.mla) compares fixed-capacity
`array<T, N>` with inline fixed-size `fixedarray<T, N>`. It demonstrates zero
padding, fill initialization, independent scalar copies, value returns,
mutable borrowing, structure fields, nested arrays, iteration, and static data.
The demo checks its results and exits with a nonzero status on failure.

```sh
build/mlang examples/fixedarray_demo.mla -o /tmp/fixedarray_demo
/tmp/fixedarray_demo
```

See the [fixedarray guide](fixedarray.md) for details and expected output.

### Compile-time functions and static initialization

- [ceval_demo.mla](../examples/ceval_demo.mla) — automatic compile-time calls,
  nested immediate functions, generic scalar calls, and examples of rejected
  runtime arguments and callbacks.
- [cinit_demo.mla](../examples/cinit_demo.mla) — mutable structure/inline-array
  globals, explicit zero initialization, and a persistent local static counter
  without a first-call initialization guard.

```sh
./build/mlang examples/ceval_demo.mla -L build -lmlang_std -o /tmp/ceval_demo
/tmp/ceval_demo
./build/mlang examples/cinit_demo.mla -L build -lmlang_std -o /tmp/cinit_demo
/tmp/cinit_demo
```


The feature-oriented index in [New Features Guide](new_features.md) covers
language and standard-library examples that are not all repeated below. The
following additional programs are useful runnable showcases:

- [Loop iteration](../examples/for_loop_example.mla) — inclusive and exclusive
  ranges, list access by index, manual `while` loops, and index/value iteration.
  See [index-based loop syntax](language_syntax.md#index-based-loops).
- [where constraints](../examples/where_constraints_demo.mla) and
  [req expressions](../examples/req_expression_demo.mla) — separate boolean
  declaration constraints from structural checks, then combine them with
  `where req(...) { ... }`.
- [Overload refinement](../examples/where_req_refinement_demo.mla) — reuse
  named structural concepts to choose between a fallback, a value record,
  and a weighted record.
- [Numeric constraints](../examples/where_req_numeric_demo.mla) — combine
  `same_as`, inline `req`, `noexcept`, nested `where`, and an integral struct
  bound.
- [Capability queries](../examples/req_capability_demo.mla) — choose
  `cexpr if` branches with structural concepts and verify that structural
  checks never execute a side-effecting call. See the [concepts guide](concepts.md).
- `examples/branch_prediction_demo.mla` — `likely` and `unlikely` hints on
  runtime branches and boolean declaration initializers.
- `examples/argparser_demo.mla`, `examples/std_compiler_demo.mla` — argument
  parsing and compiler-session API usage.
- `examples/chat.mla`, `examples/minimal_vim_demo.mla`,
  `examples/notepad_demo.mla`, and `examples/game_of_life.mla` — interactive
  terminal applications built with `std::esc`, `std::term`, and related
  modules.
- `examples/std_algorithm_genetic_demo.mla` and
  `examples/std_algorithm_genetic_esc_tsp_demo.mla` — direct genetic-algorithm
  population helpers and an animated TSP application.
- `examples/enum_backing_valid.mla`,
  `examples/enum_backing_fail_u8_explicit.mla`, and
  `examples/enum_backing_fail_u8_implicit.mla` — valid and diagnostic enum
  backing-type cases.
- `examples/update_expression.mla` — prefix/postfix `++` and `--` semantics.
- `examples/closure_thread.mla` and `examples/closures_demo.mla` — closures
  passed to worker threads and ordinary closure captures.
- `examples/ffi_add.mla`, `examples/ffi_cos.mla`,
  `examples/c_lib_usage.mla`, and `examples/c_type_mappings.mla` — C ABI and
  type-mapping examples.

### Matrix operations

Build the compiler and runtime, compile the demo, and open its interactive
screen:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4 --target mlang mlang_std
./build/mlang examples/matrix_operations.mla -L build -lmlang_std -o build/matrix_operations
./build/matrix_operations
```

Select a larger logical matrix or produce non-interactive output with:

```sh
./build/matrix_operations --size=6x7
./build/matrix_operations --batch --size=6x7
./build/matrix_operations --usesquarefloats --size=4x4
```

Interactive dimensions range from `1x1` through `10x10`. The screen redraws
only its matrix viewport after a key press, leaving the title and command bar
in place to prevent flicker. `--usesquarefloats` switches the sized demo to a
square `f64` matrix and enables `I` inverse, `D` determinant, `E` eigenvectors,
and `V` eigenvalues. It defaults to `2x2` if `--size` is omitted and reports an
error when combined with a rectangular size. Add `--batch` to either command
for sequential output.

### Bare metal and QEMU

- `examples/qemu_x86_bootloader` — two-stage x86 BIOS disk image whose MLang
  boot sector loads a separate 32-bit MLang kernel with an interactive serial
  terminal and a configurable hierarchical filesystem supporting persistent
  text writes through a full-screen modal `/bin/vi` built on
  `std::esc::freestanding`, plus `touch`, `pwd`, `ls`, `cd`, `cat`, and `sync`.
  Build and run it through `mlang.toml` with:

  ```sh
  cd examples/qemu_x86_bootloader
  ../../build/mlang pkg run demo
  ```

- `examples/qemu_aarch64_bootloader` — minimal freestanding AArch64 image that
  enters an MLang function and prints to QEMU's serial terminal. QEMU must be
  installed. Run it with:

  ```sh
  ./examples/qemu_aarch64_bootloader/run.sh
  ```

### Route planning and genetic algorithms

- `examples/kallio_pub_crawl_esc` — animated terminal `std::esc` Kallio and
  Vaasankatu pub-crawl planner. Build and run it with:

  ```sh
  ./examples/kallio_pub_crawl_esc/run_demo.sh Thu 18:00 budget=180
  ```

- `examples/kallio_bars_ga_tsp_demo.mla` — non-animated Kallio bar-crawl
  genetic TSP planner that reads `examples/kallio_bars.json`. Compile and run
  it with:

  ```sh
  ./build/mlang examples/kallio_bars_ga_tsp_demo.mla -L build -lmlang_std -o /tmp/kallio_bars_ga_tsp_demo
  /tmp/kallio_bars_ga_tsp_demo --json examples/kallio_bars.json --day fri --start 17:30 --lat-e4 601882 --lon-e4 249532 --altitude-m 24 --alcohol-percent 5.5 --max-promille 3
  ```

- `examples/mofe_ga_tsp_esc` — animated terminal pub-crawl TSP demo with
  configurable alcohol and timing settings. Run it with
  `./examples/mofe_ga_tsp_esc/run_demo.sh Thu 13:00`.
- `examples/ga_tsp` — compact genetic travelling-salesman demo; run
  `./examples/ga_tsp/run_demo.sh`.
- `examples/ga_tsp_esc` — animated `std::esc` genetic travelling-salesman
  demo; run `./examples/ga_tsp_esc/run_demo.sh`.

- `examples/mlang_attributes.mla` — combining `#[test]` and `#[derive(Debug)]`.
- `examples/cexpr_twice_demo.mla` — first-step `cexpr fn` compile-time
  evaluation with an `i32` function.
- `examples/cexpr_float_demo.mla` — first-version floating-point `cexpr fn`
  evaluation with `f32` and `f64`.
- `examples/cexpr_decl_demo.mla` — `cexpr name: Type = expr;` compile-time
  value declarations.
- `examples/cexpr_if_demo.mla` — `cexpr if` compile-time branch selection.
- `examples/cexpr_generic_type_id_demo.mla` — generic `cexpr fn` dispatch with
  `type_id(T)` in compile-time branches.
- `examples/test_fixture_example.mla` — `#[fixture]` impl with per-test
  `setup` / `teardown` hooks (run via `mlang --tests`).
- `examples/testing_mock_example.mla` — mock-based testing using `std::testing`.
- `examples/namespace_demo.mla` — C++17-style namespace blocks and
  `alias name = path` namespace aliases with qualified type names and local
  namespace type lookup.
- `examples/expect_call_example.mla` — EXPECT_CALL-style cardinality
  (`mock_expect_times` / `mock_expect_at_least` / etc.) plus programmable
  return values (`mock_will_return_*` + `mock_record_and_return_*`).
- `examples/builder_object_json_demo.mla` — @ref builder_syntax "builder
  syntax" (Option A): every clause key and container is a full `struct`
  declaration; renders as JSON via `{:json}` / `{:#json}`.
- `examples/builder_object_field_demo.mla` — @ref builder_syntax "builder
  syntax" (Option B): clause keys declared with the compact `field Name:
  Type;` form; shop-order domain covering `str8`, `i32`, and `f64` values.
- `examples/std_json_derive_demo.mla` — `#[derive(Json)]` round-trip for a
  derived struct, including inherited fields and `@property(...)` metadata in
  the emitted JSON tree.
- `examples/type_alias_demo.mla` — global/block-scoped aliases and generic
  alias use.
- `examples/dyn_trait_demo/main.mla` — `dyn Trait` function parameters,
  returns, and module-boundary dispatch.
- `examples/dyn_trait_field_demo/main.mla` — storing and calling through a
  dyn trait field.
- `examples/lambda_fold_demo.mla` — lambda and fold expression basics.
- `examples/lambda_fold_advanced.mla` — additional fold patterns over typed
  lists.
- `examples/functional_closure_fold_demo.mla` — closure-driven fold workflow.
- `examples/array_demo.mla` — fixed-capacity `array<T, N>` initialization,
  indexing, and mutation checks.
- `examples/multiarray.mla` — immutable and mutable fixed-size multidimensional
  arrays, nested-brace initialization, chained indexing, and checked writes.
- `examples/matrix_operations.mla` — element-wise matrix arithmetic, scalar
  transforms, reduction, rectangular multiplication and transpose,
  determinant/inverse, symmetric eigenvalues/eigenvectors, and mutable
  in-place operations. It prints every input and result as a labeled 2D box.
  In a terminal it opens an interactive keyboard-driven screen with gray
  matrix borders and a black-on-white command bar (`M` multiply, `F` flip,
  `I` inverse, `T` transpose, and more). Only the matrix viewport is redrawn,
  keeping the title and command bar fixed to avoid flicker. Pass `--size=6x7`
  (up to `10x10`) for a larger rectangular TUI, or combine it with `--batch`
  for sequential output. Pass `--usesquarefloats --size=4x4` to enable the
  inverse, determinant, and eigen operations on a sized square `f64` matrix.
- `examples/borrowing_v040_demo.mla` — commented, runnable 0.4.0 borrowing
  walkthrough: shared/exclusive access, last uses, disjoint fields and elements,
  reborrows, forwarded pointers, aggregates, and closure captures. Commented-out
  rejection examples show the corresponding safety checks.
- `examples/borrowing_demo.mla` — borrowing syntax and compiler-enforced
  ownership behavior.
- `examples/borrow_patterns.mla` — practical borrow patterns for containers
  and helper functions.
- `examples/platform_region_demo.mla` — source filtering with platform and
  architecture conditional regions.
- `examples/platform_inline_asm_demo.mla` — platform macros with
  architecture-specific inline assembly.
- `examples/package_manager_multi_bins` — manifest with multiple binaries.
- `examples/package_manager_dynamic_library` — manifest-built MLang dynamic
  library linked into a dependent executable target.
- `examples/package_manager_static_library` — manifest-built MLang static
  archive linked into a dependent executable target.
- `examples/package_manager_workspace_fetch` — workspace dependency fetching,
  exact Git/archive locking, offline cache use, and verification.
- `examples/package_manager_includes` — explicit child-manifest includes with
  isolated root output targets.
- `examples/package_manager_task_graph` — package task graph configuration.
- `examples/package_manager_multilanguage_example` — package build combining
  MLang, C, and C++ sources.
- `examples/type_name_property_demo.mla` — synthetic `.name` type-name
  property for values and containers.
- `examples/zero_init_demo.mla` — typed `var` zero-initialization and explicit
  `{}` initialization.
- `examples/guarded_if_while_demo.mla` — guarded `if let`, guarded `if var`,
  and guarded `while`.
- `examples/function_return_inference_demo.mla` — inferred return types for
  non-extern functions.
- `examples/container_extend_demo.mla` — `.extend(...)` across lists, maps,
  arrays, literals, and nested containers.
- `examples/property_fields_demo.mla` — `@property(...)` generated accessors,
  hidden/protected fields, and JSON metadata.
- `examples/literal_storage_safety_demo.mla` — returned literals, fill
  literals, loop literals, and nested literal-backed containers.
- `examples/std_simd_demo.mla` — SIMD-friendly vector add/subtract/multiply,
  horizontal reductions, running sums, min/max searches, boolean checks,
  integer gate logic, uniform shifts over numeric lists, and packed BitSet
  operations.
- `examples/std_ipc_named_pipe_demo.mla` — named-pipe IPC roundtrip using
  `std::ipc::NamedPipe` over Unix FIFOs or Windows named pipes.
- `examples/std_ipc_local_socket_demo.mla` — local stream socket IPC roundtrip
  using `std::ipc::LocalListener` and `std::ipc::LocalStream`.
- `examples/std_audio_sine_demo.mla` — list/select output device IDs from the
  command line and play through `std::audio`, using CoreAudio on macOS or JACK2
  on Linux.
- `examples/std_audio_pcm_queue_demo.mla` — generate an interleaved stereo PCM
  block entirely in MLang and play it through the bounded `std::audio` queue.
- `examples/std_audio_vst3_style_preview.mla` — VST3-style note preview through
  `std::audio`, cross-linked with `examples/package_manager_vst3_coreaudio_synth`.
- `examples/std_audio_simd_dsp_demo.mla` — SIMD-shaped DSP block using
  `std::simd` for vector gain/mix/envelope math before previewing through
  `std::audio`, with command-line device/sample-rate/buffer selection.
- `examples/std_audio_insert_stack_demo.mla` — process the default stereo input
  through ordered gain, low-pass, and distortion inserts, then mix a filtered
  feedback-delay rack into the output with independent dry/wet gains. Build it
  with `./build/mlang -o build/std_audio_insert_stack_demo examples/std_audio_insert_stack_demo.mla`
  and run `./build/std_audio_insert_stack_demo` (microphone permission is needed
  on macOS; a running JACK2 server is needed on Linux).
- `examples/std_audio_mixer_routing_demo.mla` — Ableton-style routing from the
  default input through an audio track and processing bus, plus a post-fader
  send into a filtered delay return and live click-free volume/pan automation,
  before all paths reach one master output.
  Build with `./build/mlang -o build/std_audio_mixer_routing_demo examples/std_audio_mixer_routing_demo.mla`
  and run `./build/std_audio_mixer_routing_demo --list`, followed by for example
  `./build/std_audio_mixer_routing_demo --input=1 --output=2 --buffer=32`;
  after startup it verifies that hardware input frames are arriving and prints
  the latest input peak;
  headphones are recommended to prevent microphone feedback.
- `examples/std_usb_demo.mla` — enumerate USB devices through libusb.
- `examples/std_bluetooth_demo.mla` — scan and list nearby BLE peripherals on macOS or Linux.
- `examples/std_midi_demo.mla` — list CoreMIDI or JACK MIDI ports, monitor a
  selected input without blocking, and send a configurable Note On/Off pair.
- `examples/std_midi_patchbay_demo.mla` — create multiple MIDI ports inside one
  backend client and route one input to one or two outputs while monitoring it.
- `examples/dsp_convolution_demo.mla` — full, same, and valid convolution via
  `dsp::convolution`.
- `examples/dsp_fft_demo.mla` — forward/inverse transforms via `dsp::fft`.
- `examples/package_manager_coreaudio_filter` — real-time CoreAudio playback
  of `examples/fft_example/illusion.wav` with click-free 12/24 dB low-pass,
  high-pass, and band-pass sweeps, configurable resonance peaks, and CoreAudio
  output selection by integer device id. Fractional playback can compare nearest,
  linear, Hermite, cubic, and bicubic-reduction interpolation modes.
  Its `demo` task and DSP processor are written in MLang and use `std::audio`.
- `examples/package_manager_moog_ladder_sequence` — alternating square/saw bass
  sequence with amplitude and filter ADSRs, a continuous phrase-length cutoff
  sweep, and compensated 12/18/24 dB ladder filtering through `std::audio`.
  Its optional `tb303` voice adds an original 16-step acid pattern with rests,
  accents, slides, and asymmetric analog-style distortion.
- `examples/package_manager_delay_audio` — WAV/AIFF playback through selectable
  forward or stereo ping-pong delay, with low-pass/high-pass feedback filtering,
  damping, feedback, wet mix, and rendered tail controls.
- `examples/package_manager_reverb_techno` — MLang-only 130 BPM techno
  sequencer using included kick and clap WAV samples. It sends the clap through
  selectable hall, room, plate, gated, reverse, or nonlinear `dsp::reverb2`
  modes and streams a 30-second render through `std::audio`, with clap dry/wet
  control, output device selection, and sample-rate conversion.
- `examples/package_manager_reverb2_trance` — configurable-BPM bass-drum,
  trance-clap, and randomized sixteenth-note closed/open hi-hat sequence using
  the independently implemented `dsp::reverb2`. It includes the
  original seven preset names plus custom and infinite-hall modes, with detailed
  gate, decay, diffusion, tone, modulation, stereo, predelay, and mix controls.
  An adjustable analog-color stage feeds a linked-stereo look-ahead limiter on
  the final master output.

  ```sh
  ../../build/mlang pkg run demo \
    --option bpm=138 \
    --option reverb_type=gated \
    --option kick_gain_db=0 \
    --option clap_gain_db=12 \
    --option hihat_gain_db=-3 \
    --option hihat_randomization=0.12 \
    --option hihat_seed=-1 \
    --option clap_mix=0.72 \
    --option limiter_threshold_db=-6 \
    --option limiter_release_ms=180 \
    --option distortion_drive_db=7 \
    --option distortion_mix=0.15 \
    --option distortion_bias=0.04 \
    --option distortion_tone_hz=8500 \
    --option distortion_scope=drums-pre-reverb \
    --option gate_release_ms=180 \
    --option gate_threshold=0.001 \
    --option predelay_ms=20 \
    --option gate_attack_ms=1 \
    --option gate_hold_ms=145
  ```

### Package-manager dynamic library

`examples/package_manager_dynamic_library` builds the `arithmetic` MLang
dynamic library before linking it into `dynamic_library_demo`. From the
repository root, build and run it with:

```sh
cd examples/package_manager_dynamic_library
../../build/mlang pkg build
./build/dynamic_library_demo
```

A successful run prints:

```text
dynamic library results: sum=42, product=42
```

The build directory should contain the executable and the platform-specific
library. Verify the artifacts with:

```sh
find build -maxdepth 1 -type f -name '*arithmetic*' -print
test -x build/dynamic_library_demo
```

The library is named `libarithmetic.dylib` on macOS,
`libarithmetic.so` on Linux, or `arithmetic.dll` with
`libarithmetic.dll.a` on Windows/MinGW. The executable runs without setting a
separate library-path environment variable because the package manager embeds
a loader-relative runtime path.

### Package-manager static library

`examples/package_manager_static_library` archives MLang code into
`libarithmetic_static.a` and links it into `static_library_demo`:

```sh
cd examples/package_manager_static_library
../../build/mlang pkg build
test -f build/libarithmetic_static.a
./build/static_library_demo
```

A successful run prints:

```text
static library results: difference=42, square=49
```

Inspect the archive and verify the binary does not reference the internal
library dynamically:

```sh
ar -t build/libarithmetic_static.a
if command -v otool >/dev/null 2>&1; then
  ! otool -L build/static_library_demo | grep -q arithmetic_static
elif command -v ldd >/dev/null 2>&1; then
  ! ldd build/static_library_demo | grep -q arithmetic_static
fi
```

### Package-manager path dependencies

`examples/package_manager_path_dependencies` builds three independent MLang
packages connected by two local dependency edges. It demonstrates transitive
resolution, semantic version requirements, graph inspection, locking, and
dynamic-library linkage:

```sh
./examples/package_manager_path_dependencies/run_demo.sh
```

The graph is `path_dependency_app -> core -> math`; the final executable
prints `transitive path dependency result: 42`.

### Package-manager build ergonomics

`examples/package_manager_build_ergonomics` combines named profiles, an
optional dependency activated by a feature, workspace package selection,
content-addressed artifact reuse, and vendoring:

```sh
./examples/package_manager_build_ergonomics/run_demo.sh
```

The two applications are selected independently. The script builds and runs
`ergonomic_app` in `dev`, cleans its local outputs, rebuilds it from the global
cache, then vendors the locked dependency graph and runs a `release` build in
locked offline mode. Successful runs print `ergonomic app result: 42`, cache
hit messages, and `utility app selected independently`.

### Package-manager ecosystem

`examples/package_manager_ecosystem` creates a temporary RSA key pair and
local registry, then exercises signed packaging, publication, semantic-version
installation, checksum/signature verification, an installation receipt,
CycloneDX output, and advisory severity policies:

```sh
./examples/package_manager_ecosystem/run_demo.sh
```

A successful run executes the installed binary and prints `signed registry
package installed successfully`. Generated secrets and registry/install state
stay below the example's ignored `build/` directory.

## Focused regression examples

Some new features are best represented by compact compiler regression tests
instead of standalone example programs:

- `tests/mla_tests.cpp` — fixed-capacity array overflow checks and additional
  `.extend(...)` regression cases.
- `tests/if_let_var_combinations_tests.mla` — additional guarded `if let` /
  `if var` combinations.
- `tests/while_guard_tests.mla` — additional guarded `while` forms.
- `tests/borrow_checker_tests.mla` — ownership and borrow diagnostics.
