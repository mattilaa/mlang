# Third-party notices

MLang is distributed under the [MIT License](LICENSE). Its release packages also
contain the third-party work listed here. The full license texts are in
[`licenses/`](licenses).

| Component | License | Included in | Text |
| --- | --- | --- | --- |
| [LLVM](https://llvm.org) | Apache 2.0 with LLVM Exceptions | `mlang` (linked statically) | [LLVM.txt](licenses/LLVM.txt) |
| LLVM's regular expression library, by Henry Spencer | Spencer license and BSD 3-Clause | `mlang`, as part of LLVM | [LLVM-regex.txt](licenses/LLVM-regex.txt) |
| [xxHash](https://github.com/Cyan4973/xxHash) | BSD 2-Clause | `mlang`, as part of LLVM | [xxHash.txt](licenses/xxHash.txt) |
| [RapidJSON](https://github.com/Tencent/rapidjson) | MIT | `mlang` and `libmlang_std.a`, so also programs that use `std::json` | [RapidJSON.txt](licenses/RapidJSON.txt) |

RapidJSON's `bin/jsonchecker` directory, which uses the JSON License, is not used
or distributed.

OpenSSL (Apache 2.0), Z3 (MIT), and zstd (BSD 3-Clause) are loaded from the
user's system and are not part of MLang's own packages. A package that bundles
them must include their licenses.

Flex and Bison generate the lexer and parser. Their licenses allow distributing
the generated code under MLang's license. [GoogleTest](https://github.com/google/googletest)
(BSD 3-Clause) is downloaded only to build the tests. Examples may download other
projects, such as the VST3 SDK and cJSON, under their own licenses.
