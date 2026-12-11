$ErrorActionPreference = 'Stop'

$dist = Split-Path -Parent $PSScriptRoot
$workspace = Split-Path -Parent (Split-Path -Parent $dist)
$tiny = Join-Path $workspace 'tiny'
$destination = Join-Path $dist 'executable'
$backend = Join-Path $destination 'tcc'
New-Item -ItemType Directory -Force -Path $backend | Out-Null

foreach ($item in 'tcc.exe', 'libtcc.dll', 'include', 'lib', 'COPYING') {
    Copy-Item -LiteralPath (Join-Path $tiny $item) -Destination $backend -Recurse -Force
}

$sources = 'main.c', 'compiler.c', 'lexer.c', 'parser.c', 'sema.c', 'emit_c.c', 'package_manifest.c', 'package_build.c', 'vendor\tomlc17\tomlc17.c' |
    ForEach-Object { Join-Path $PSScriptRoot $_ }
$arguments = @('-std=c99', '-Wall', '-Wl,--dynamicbase', '-o', (Join-Path $destination 'vo4c.exe')) +
    $sources + '-lshell32'
& (Join-Path $tiny 'tcc.exe') @arguments
if ($LASTEXITCODE -ne 0) {
    throw "Could not build vo4c.exe with TCC"
}
