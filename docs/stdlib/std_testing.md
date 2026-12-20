# std::testing

Module file: `stdlib/std/testing.mla`

GoogleTest-like non-fatal expectation helpers:
- `expect_true(cond: bool)`
- `expect_false(cond: bool)`
- `expect_eq(expected, actual)` overloads for `i64`, `bool`, `str8`, `f32`, `f64`
- `expect_eq_i32(expected: i32, actual: i32)`
- `expect_eq_i64(expected: i64, actual: i64)`
- `expect_not_eq(left, right)` overloads for `i64`, `bool`, `str8`, `f32`, `f64`
- `expect_not_eq_i32(left: i32, right: i32)`
- `expect_not_eq_i64(left: i64, right: i64)`
- `expect_array_eq(expected, actual)` overloads for `list<i64>`, `list<i32>`, `list<bool>`, `list<str8>`
- `expect_array_not_eq(left, right)` overloads for `list<i64>`, `list<i32>`, `list<bool>`, `list<str8>`

A failed `expect_*` records a failure and allows the test to continue. The test
runner marks the test as failed if any recorded failures remain when the test
returns, including void tests and fixture setup or teardown. Counters are
initialized before each test, so failures do not carry over to the next test.

Fatal verify helpers (abort on failure):
- `verify_true(cond: bool)`
- `verify(cond: bool)` (alias of `verify_true`)
- `verify_false(cond: bool)`
- `verify_eq(expected, actual)` overloads for `i64`, `bool`, `str8`, `f32`, `f64`
- `verify_eq_i32(expected: i32, actual: i32)`
- `verify_eq_i64(expected: i64, actual: i64)`
- `verify_not_eq(left, right)` overloads for `i64`, `bool`, `str8`, `f32`, `f64`
- `verify_not_eq_i32(left: i32, right: i32)`
- `verify_not_eq_i64(left: i64, right: i64)`
- `verify_array_eq(expected, actual)` overloads for `list<i64>`, `list<i32>`, `list<bool>`, `list<str8>`
- `verify_array_not_eq(left, right)` overloads for `list<i64>`, `list<i32>`, `list<bool>`, `list<str8>`

Failure diagnostics for `expect_eq`/`verify_eq` and `expect_not_eq`/`verify_not_eq`
include compared values (`expected/actual` or `left/right`) in log output.

Counters/result helpers:
- `reset()` clears the current counters and quiet mode. Tests of the assertion
  helpers can use it after inspecting deliberately recorded failures.
- `checks() -> i32`
- `failures() -> i32`
- `status() -> i32` (`0` when no failures, else `1`)

Typical test usage:

```mla
mod std::testing;
use std::testing::*;

#[test]
fn test_demo() {
    reset();
    expect_true(2 > 1);
    verify_eq("ok", "ok");
    verify_not_eq("left", "right");
}
```

### Mocks (EXPECT_CALL-style)

`mock` carries an opaque handle that names a per-mock bag of call entries.
Each entry tracks its actual call count, an optional cardinality expectation,
and a FIFO queue of programmed return values. The user writes the mock
function body by hand; `mock_record_and_return_*` records the invocation and
returns the next queued value (or the supplied default when the queue is
empty).

mock construction and lifetime:
- `mock_new() -> mock`
- `mock_free(handle: i64)`
- `mock_reset(handle: i64)`

Cardinality expectations (one per call name; later calls overwrite):
- `mock_expect_times(handle, name, n: i32)` — call must happen exactly `n` times
- `mock_expect_at_least(handle, name, n: i32)`
- `mock_expect_at_most(handle, name, n: i32)`
- `mock_expect_never(handle, name)`
- `mock_expect_call(handle, name, expected_calls: i32)` — alias of `mock_expect_times`

Programmable return values (queued, FIFO):
- `mock_will_return_i32(handle, name, value)`
- `mock_will_return_i64(handle, name, value)`
- `mock_will_return_bool(handle, name, value)`
- `mock_will_return_str8(handle, name, value)`
- `mock_will_return_f32(handle, name, value)`
- `mock_will_return_f64(handle, name, value)`

Used inside hand-written mock bodies (records the invocation AND returns the
next programmed value, or `default_value` if the queue is empty):
- `mock_record_and_return_i32(handle, name, default_value) -> i32`
- `mock_record_and_return_i64(handle, name, default_value) -> i64`
- `mock_record_and_return_bool(handle, name, default_value: bool) -> bool`
- `mock_record_and_return_str8(handle, name, default_value: str8) -> str8`
- `mock_record_and_return_f32(handle, name, default_value: f32) -> f32`
- `mock_record_and_return_f64(handle, name, default_value: f64) -> f64`

Inspection / verification:
- `mock_called(handle, name)` — record an invocation manually (no return value)
- `mock_calls(handle, name) -> i32` — current count
- `mock_verify(handle) -> bool` — checks all cardinalities; logs failures
  with `expected=N actual=M` (or `expected at least=…`, etc.)

Worked example:

```mla
fn fake_send(handle: i64) -> i32 {
    return mock_record_and_return_i32(handle, "send", -1);
}

#[test]
fn test_send_called_twice_with_programmed_returns() {
    let m: mock = mock_new();
    mock_expect_times(m.handle, "send", 2);
    mock_will_return_i32(m.handle, "send", 42);
    mock_will_return_i32(m.handle, "send", 99);

    expect_eq_i32(42, fake_send(m.handle));
    expect_eq_i32(99, fake_send(m.handle));
    expect_true(mock_verify(m.handle));
    mock_free(m.handle);
}
```
