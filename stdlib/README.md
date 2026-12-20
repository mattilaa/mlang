# MLang stdlib (editor-only)

This directory contains stdlib modules used by editor tooling
(e.g., go-to-definition in uvim) and by the compiler at build time.
These files are installed to the user prefix on `make install`.

Currently provided:
- `types.mla`: built-in primitive and generic types.
- `macros.mla`: built-in macros (println!, format!, assert_eq!, ...).
- `attributes.mla`: built-in attributes (`#[derive(Debug)]`,
  `#[derive(Json)]`, `#[test]`).
- `test.mla`: test framework helpers (test::assert, test::run_all).

- `std/concepts.mla`: named compile-time concepts (`same_as`, `integral`,
  `signed_integral`, `unsigned_integral`, `floating_point`, `arithmetic`) for
  generic parameter bounds and `where` clauses.
- `std/math.mla`: generic math helpers (backed by libmlang_std).
- `std/bench.mla`: benchmark helpers for anti-optimization barriers
  (`do_not_optimize_i64`, `do_not_optimize_i32`, `clobber_memory`).
- `std/array.mla`: documentation/navigation anchors for the compiler-provided
  fixed-capacity `array<T, N>` type.
- `std/ringbuffer.mla`: fixed-capacity `f32` history storage for numeric and
  realtime DSP algorithms, with allocation-free reads/writes after creation.
- `std/radio.mla`: SDR baseband I/Q conversion, frequency mixing, FM and AM
  demodulation, FIR decimation, biquad filters, FFT and carrier detection.
- `std/audio.mla`: CoreAudio/JACK stereo output, decoded PCM files, reusable
  PCM blocks, and bounded realtime queues.
- `std/midi.mla`: CoreMIDI/JACK MIDI device discovery, nonblocking input
  polling, raw MIDI packets, channel-message output helpers, and multi-port
  patchbay routing inside one backend client.
- `std/usb.mla`: libusb device enumeration, interface management, binary
  control, bulk and interrupt transfers with reusable buffers.
- `std/bluetooth.mla`: CoreBluetooth on macOS and BlueZ on Linux for BLE central
  scanning, GATT discovery, binary reads/writes, and nonblocking notification polling.
- `std/testing.mla`: GoogleTest-like expectation helpers
  (`expect_true`, `expect_false`, `expect_eq`, `expect_not_eq`,
  `expect_array_eq`, `expect_array_not_eq`; and fatal
  `verify_eq`, `verify_not_eq`, `verify_array_eq`, `verify_array_not_eq`) with non-fatal
  failure counting via `reset/checks/failures/result`, plus lightweight mocks
  (`Mock`, `mock_new`, `mock_expect_call`, `mock_called`, `mock_verify`).
  A failed `expect_*` contributes to the final test result. Use it when a test
  should continue after a failed check (non-fatal),
  and `verify_*` when a failed check should abort the test immediately (fatal).
- `std/expected.mla`: C++23 `std::expected`-style `transform`,
  `transform_error`, `and_then`, `or_else`, and `value_or` operations for the
  built-in `result<T, E>` type, plus lazy `value_or_else`.
- `std/optional.mla`: C++23 `std::optional`-style `transform`, `and_then`,
  `or_else`, and `value_or` operations for the built-in `option<T>` type, plus
  lazy `value_or_else`.
- `std/thread.mla`: thread/concurrency helpers (join/mutex/atomic wrappers).
- `std/concurrent.mla`: higher-level concurrency coordination helpers
  (`WaitGroup` for cross-thread joining and `OrderedGate` for deterministic
  turn-based task ordering).
- `std/io.mla`: stdin/stdout helpers with synchronization support
  (`stdin()`, `stdout()`, `lock(stdout())`, `write_sync`, `writeln_sync`)
  and scope-exit destructor for `StdoutLock`.
  Also includes stderr writes/flush, stream buffering controls
  (`set_stdin_buffering`, `set_stdout_buffering`, `set_stderr_buffering`)
  and non-blocking stdin reads (`read_line_nonblocking`,
  `read_keys_nonblocking`, `read_key_nonblocking`).
- `std/log.mla`: line-oriented logging helpers (`out`, `warn`, `err`) that
  write to stdout/stderr by default and can append-forward all levels or
  individual levels to configurable log file paths. Also includes `Log`
  instances created with a file path up front, timestamp prefixes, and
  configurable timestamp colors.
- `std/log/json.mla`: structured JSON logging with heterogeneous generic packs,
  named fields (`kv`), nested objects (`json_object`), compact records and
  output (`json_record`, `log_json`), and pretty versions
  (`json_record_pretty`, `log_json_pretty`).
- `std/strbuf.mla`: string allocation + utility helpers
  (`new/with_capacity/free`, len/compare/find/rfind/repeat,
   `pad_left/pad_right`, numeric padding helpers
   `pad_i64_left/pad_i64_right/zpad_i64`, UTF-8<->UTF-16 converters and helpers).
- `std/bytes.mla`: dynamic raw byte buffer helpers for protocol/binary payloads
  (reserve/append/index/set, binary-safe `to_hex`, text-oriented `to_string`).
- `std/hash.mla`: stable 64-bit hashing helpers
  (`hash_str`, `hash_str16`, `hash_i64`, `hash_bool`, `combine`, `to_hex`,
   and incremental `Hasher`).
- `std/gps.mla`: latitude/longitude helpers for routing and TSP-style code
  (`point`, `deg_to_rad`, `distance_m`, `project_points`, `project_xs`,
   `project_ys`).
- `std/platform.mla`: multiplatform detection helpers built on
  builtin macros (`windows!()`, `posix!()`, `linux!()`, `macos!()`,
  `x64!()`, `aarch64!()`).
- `std/serde.mla`: binary serialization/deserialization helpers with
  growable output buffer and sequential reader
  (`binary::write_*`, `reader::read_*`, file roundtrip helpers, and
  a serialization trait for custom types).
- `std/protocol.mla`: base framed TCP protocol transport helpers intended for
  project-level derived protocol stacks (`opcode + payload` framing).
- `std/json.mla`: JSON parse/stringify + object/array navigation and iterators
  (`json_doc::parse/from_file`, `json_doc::stringify`,
   `json_value::get/index/as_*`, `iter_array`, `iter_object`),
  backed by RapidJSON. `#[derive(Json)]` also synthesizes
  `value.to_json()` / lowercase `from_json(text)` constructors for supported structs,
  including inherited fields and `@property(...)` metadata.
- `std/net.mla`: TCP client/server over libc sockets
  (`tcp_listener::bind/accept/local_port`, `tcp_stream::connect/read/write`,
   `set_nonblocking`, `set_read_timeout_ms`, `set_write_timeout_ms`,
   `try_clone`, `from_handle`/`raw_handle` for multithread handoff, and
   listener backlog tuning via `set_backlog`).
- `std/ssl.mla`: TLS client/server streams over OpenSSL
  (`tls_stream::connect/connect_with_options/read/write/close`,
   `tls_listener::bind/accept/local_port`, and raw-handle handoff helpers for
   multithreaded local TLS servers).
- `std/regex.mla`: POSIX regular expression helpers
  (`regex::compile/is_match/find_start/find_end/match_start/match_end/close`)
  with error retrieval via `std::regex::last_error()`.
- `std/algorithm.mla`: algorithm namespace root with submodules:
  - `std::algorithm::fuzzy`: subsequence fuzzy matching/ranking
    (`is_match`, `score`, `filter_indices`, `best_index`)
  - `std::algorithm::order`: ordered-sequence helpers for `list<i64>`
    (`sort_i64`, `reverse_i64`, `is_sorted_i64`, `unique_sorted_i64`,
     `lower_bound_i64`, `upper_bound_i64`, `binary_search_i64`)
  - `std::algorithm::numeric`: numeric helpers for `list<i64>`
    (`accumulate_i64`, `partial_sum_i64`, `adjacent_difference_i64`,
     `inner_product_i64`)
  - `std::algorithm::ranges`: C++20 ranges-style helpers for `list<i64>`
    (`unique_i64`, `unique_stable_i64`, `find_i64`, `count_i64`,
     `contains_i64`, `remove_i64`, `take_i64`, `drop_i64`)
  - `std::algorithm::rand`: random helpers mirroring `std::rand`
  - `std::algorithm::regex`: regex helpers mirroring `std::regex`
  - `std::algorithm::genetic`: GA helpers for genome/population evolution,
    including flat-population genome extraction/replacement.
- [`std::ranges::views`](../docs/stdlib/std_ranges_views.md): lazy, indexable list prefix/suffix views
- `std/esc.mla`: ANSI terminal escape helpers with named color/cursor values
  cursor control (`fg/bg/reset`, `bold_on/off`, `underline_on/off`,
  `cursor_code`, `cursor_move`), auto-disabled when `std::term::supports_ansi()`
  is false.
- `std/term.mla`: terminal capability + termios helpers
  (`stdin/stdout/stderr` tty detection, size, color level/truecolor, and
  stdin raw mode enable/restore, plus `supports_ansi()` convenience check).
- `std/image.mla`: image probing and terminal image rendering helpers
  (`probe`, `render_truecolor`, `render_truecolor_with_mode`) for converting
  decoded images into truecolor terminal glyph output with a caller-selected
  terminal cell resolution. Includes block, density, edge-aware ASCII,
  Unicode line-art, ASCII ramp, quadrant, and braille-oriented glyph modes for
  different detail levels and terminal compatibility tradeoffs.
- `std/fs.mla`: filesystem helpers including current directory inspection and
  mutation (`cwd`, `parent_dir`, `mkdir_p`, `remove_tree`, `chdir`), file I/O,
  buffered line reading, recursive globbing, and whole-file text helpers.
- `std/env.mla`: runtime environment helpers including argv access, help text
  rendering, process cwd, stdout/stderr printing, and environment variable
  lookup via `get(name)`.
- `std/unordered.mla`: hash-backed unordered containers
  (`HashMapI64I64`, `QuickMapI64I64`, `QuickMapVecI64I64`, `HashSetI64`) plus C++-style wrappers
  (`UnorderedMap<K,V>`, `UnorderedSet<T>`, `Vector<T>`).
