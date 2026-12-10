# VO4

VO4 is an experimental programming language. The compiler is written in C and translates VO4 source into C. On Windows it uses TinyCC to produce an executable.

## Build on Windows

Provide a Windows TinyCC distribution under the repository's `tiny/` directory. The build expects `tcc.exe`, `libtcc.dll`, `include/`, `lib/`, and `COPYING` there.

```powershell
& .\transpiler\dist\src\build.ps1
& .\transpiler\dist\executable\vo4c.exe .\language_synx_sample\23_string_operations\main.vo4
& .\language_synx_sample\tests\run.ps1
```

The compiler and its bundled local backend are built under `transpiler/dist/executable/`. The sample executable is written beside its source.

See [syntax decisions](syntax_design_decision.md), [language design decisions](language-design-decisions.md), and [examples](language_synx_sample).
