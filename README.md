# VO4

VO4 is an experimental programming language. The compiler is written in C and translates VO4 source into C. On Windows it uses TinyCC to produce an executable.

## Current implementation status

The compiler currently supports functions and control flow, structs, classes, enums, switch statements and expressions, weak and embedded object references, inheritance and interfaces, strings, lists, maps, sets, modules, and a subset of generics. Examples and tests under `language_synx_sample/` show the implemented surface.

The implementation is a subset of the broader design. Custom exceptions, typed and universal catches, rethrow, cleanup during exception propagation, and `finally` are implemented. Invalid checked enum conversion raises the catchable `EnumConversionError`; other built-in runtime faults and out-of-memory conditions are not catchable. Flags, coroutines and tasks, isolates and channels, async I/O, and native FFI remain future work. Switch patterns are limited to constants, null, runtime class types, and shallow struct destructuring. See the [implementation roadmap](language-design-v1-corrected.md#16-implementation-roadmap) and [syntax decisions](syntax_design_decision.md).

The allocation-probe tests track live allocation blocks and requested bytes, reject unknown/double frees, and require all tracked allocations to be released at process exit. They also sweep injected allocation failures and self-test leak detection. This is stronger regression evidence, not a formal memory-safety proof.

## Build on Windows

Provide a Windows TinyCC distribution under the repository's `tiny/` directory. The build expects `tcc.exe`, `libtcc.dll`, `include/`, `lib/`, and `COPYING` there.

```powershell
& .\transpiler\dist\src\build.ps1
& .\transpiler\dist\executable\vo4c.exe .\language_synx_sample\23_string_operations\main.vo4
& .\language_synx_sample\tests\run.ps1
```

The regression suite includes a deterministic, five-seed lifetime stress test and sweeps all 2,309 allocation points it exercises. For optional use-after-free checks, run `.\language_synx_sample\tests\run_asan_tests.ps1` after building VO4. It runs the same stress case and ownership/cleanup fixtures with MSVC AddressSanitizer, only to instrument generated C in temporary test executables; the VO4 compiler and normal executable pipeline continue to use TinyCC exclusively.

The ASan lane enables `VO4_RUNTIME_VALIDATE`, which checks weak-reference counts against live weak locals, inherited object fields, and weak collection entries at stable statement boundaries. These debug checks and their type visitors are excluded from normal generated executables.

The ASan lane also includes negative self-tests that intentionally duplicate a tracked weak slot or add an unmatched weak retain and require the exact-count validator to reject both.

The compiler and its bundled local backend are built under `transpiler/dist/executable/`. The sample executable is written beside its source.

See [syntax decisions](syntax_design_decision.md), [language design decisions](language-design-decisions.md), and [examples](language_synx_sample).
