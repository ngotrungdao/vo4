# VO4

VO4 is an experimental programming language. The compiler is written in C and translates VO4 source into C. On Windows it uses TinyCC to produce an executable.

## Current implementation status

The compiler currently supports functions and control flow, structs, classes, enums, switch statements and expressions, weak and embedded object references, inheritance and interfaces, strings, lists, maps, sets, modules, and a subset of generics. Examples and tests under `language_synx_sample/` show the implemented surface.

The implementation is a subset of the broader design. Custom exceptions, typed and universal catches, rethrow, cleanup during exception propagation, and `finally` are implemented. Invalid checked enum conversion raises the catchable `EnumConversionError`; other built-in runtime faults and out-of-memory conditions are not catchable. Flags, coroutines and tasks, isolates and channels, async I/O, and native FFI remain future work. Switch patterns are limited to constants, null, runtime class types, and shallow struct destructuring. See the [implementation roadmap](language-design-v1-corrected.md#16-implementation-roadmap) and [syntax decisions](syntax_design_decision.md).

## Build on Windows

Provide a Windows TinyCC distribution under the repository's `tiny/` directory. The build expects `tcc.exe`, `libtcc.dll`, `include/`, `lib/`, and `COPYING` there.

```powershell
& .\transpiler\dist\src\build.ps1
& .\transpiler\dist\executable\vo4c.exe .\language_synx_sample\23_string_operations\main.vo4
& .\language_synx_sample\tests\run.ps1
```

The compiler and its bundled local backend are built under `transpiler/dist/executable/`. The sample executable is written beside its source.

See [syntax decisions](syntax_design_decision.md), [language design decisions](language-design-decisions.md), and [examples](language_synx_sample).
