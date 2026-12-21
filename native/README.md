# luau-decompiler-cpp

C++20 port of the **Luau disassembler and decompiler** pipeline from [`jte/lua-decompiler`](https://github.com/jte/lua-decompiler) (dual-licensed Apache-2.0 / MIT).

By request, this port includes **only** bytecode parsing, disassembly, CFG export, and decompilation—**no deobfuscator passes**, debugger, or web frontend.

## What's Included

| Component | Header / Source | Purpose |
| --- | --- | --- |
| Bytecode model | `include/luau_dec/proto.hpp` | `Proto`, `LuaConstant`, `UpvalDesc`, `LocVar` |
| Luau bytecode parser | `include/luau_dec/parser.hpp`, `src/parser.cpp` | Parses raw Luau bytecode (versions 3–14) with automatic Roblox opcode decoding (`× 227` / inverse `× 203`) |
| Disassembler | `include/luau_dec/disasm.hpp`, `src/disasm.cpp` | Human-readable Luau bytecode listing (opcodes 0–94, AUX decoding, recursive sub-protos) |
| AST & pretty-printer | `include/luau_dec/ast.hpp`, `src/printer.cpp` | Lua/Luau AST nodes and precedence-aware source printer (`continue`, compound-friendly formatting, escaping) |
| IR decoder | `include/luau_dec/ir.hpp`, `src/ir.cpp` | Version-independent IR + `decode_luau` |
| Decompiler | `include/luau_dec/decompiler.hpp`, `src/decompiler.cpp` | CFG builder, Graphviz DOT export, register lifting, expression folding, control-flow structuring (`if`/`elseif`/`else`, `while`, `repeat`, numeric & generic `for`, `continue`, `__pc` fallback for irreducible flow), naming, `local` placement |
| Engine API | `include/luau_dec/engine.hpp`, `src/engine.cpp` | `parse()`, `run()`, `process()` (`Disassemble`, `Decompile`, `Cfg`) |
| CLI | `src/main.cpp` | Command-line tool: `--disassemble`, `--decompile`, `--dump-cfg` |
| Tests | `tests/test_luau.cpp` | Verifies plain and Roblox-encoded Luau bytecode disassembly, CFG export, and decompilation |

## Building

Requires a C++20 compiler (`g++` 12+, `clang++` 15+, or MSVC 2022+). No external dependencies.

### With Make
```bash
make
make test
```

### With CMake
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

## Usage

```bash
# Decompile Luau bytecode to .luau source
./luau-decompiler input.luac output.luau --decompile

# Disassemble Luau bytecode listing
./luau-decompiler input.luac output.txt --disassemble

# Export top-level CFG as Graphviz DOT
./luau-decompiler input.luac output.dot --dump-cfg
```

## Limitations (inherited from `jte/lua-decompiler`)

- Only raw Luau bytecode is accepted (not compressed client containers).
- Type annotations are not stored in bytecode and cannot be recovered.
- Experimental Luau class opcodes are listed by name in the disassembler but not decompiled.
- No deobfuscation passes are included.

## License

Dual-licensed under Apache-2.0 (`LICENSE-APACHE`) or MIT (`LICENSE-MIT`), matching the original `jte/lua-decompiler` repository.
