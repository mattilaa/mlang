# std::strbuf

Module file: `stdlib/std/strbuf.mla`

### Allocation
- `new() -> str8`
- `with_capacity(capacity: i64) -> str8`
- `free(buf: str8) -> void`

### Dynamic builder
- `string_builder`
- `builder_new(initial_capacity: i64) -> string_builder` (default page: 256 bytes)
- `builder_with_page(initial_capacity: i64, page_size: i64) -> string_builder`
- `builder_is_valid(builder: string_builder) -> i32`
- `builder_len(builder: string_builder) -> i64`
- `builder_capacity(builder: string_builder) -> i64`
- `builder_set_page_size(builder: string_builder, page_size: i64) -> i32`
- `builder_clear(builder: string_builder) -> i32`
- `builder_reserve(builder: string_builder, min_capacity: i64) -> i32`
- `builder_append(builder: string_builder, s: str8) -> i64` (bytes appended, `-1` on failure)
- `builder_append_char(builder: string_builder, ch: i32) -> i64` (`1` on success, `-1` on failure)
- `builder_to_string(builder: string_builder) -> str8` (clone)
- `builder_take_string(builder: string_builder) -> str8` (moves out current buffer and resets builder)
- `builder_free(builder: string_builder) -> void`

### String helpers
- `len(s: str8) -> i64`
- `byte_at(s: str8, index: i64) -> i32` (the byte 0-255, -1 outside the string)
- `to_bytes(s: str8) -> list<i32>` (every byte, 0-255, e.g. for binary formats)
- `is_empty(s: str8) -> i32`
- `clone(s: str8) -> str8`
- `eq(a: str8, b: str8) -> i32`
- `compare(a: str8, b: str8) -> i64`
- `starts_with(s: str8, prefix: str8) -> i32`
- `ends_with(s: str8, suffix: str8) -> i32`
- `contains(s: str8, needle: str8) -> i32`
- `find(s: str8, needle: str8) -> i64`
- `rfind(s: str8, needle: str8) -> i64`
- `concat(a: str8, b: str8) -> str8`
- `repeat(s: str8, count: i64) -> str8`
- `trim(s: str8) -> str8`
- `ltrim(s: str8) -> str8`
- `rtrim(s: str8) -> str8`
- `fixed(value: f64, digits: i32) -> str8` formats a number with the requested
  decimal places, rounds half away from zero in the safely scaled range, and
  returns `null` for non-finite values. Negative precision is treated as zero.
  The returned string is allocated and should be freed by the caller.

### Unicode conversion
- `to_utf16(s: str8) -> str16`
- `from_utf16(s: str16) -> str8`
- `to_utf8(s: str16) -> str8`
- `free_utf16(s: str16) -> void`
