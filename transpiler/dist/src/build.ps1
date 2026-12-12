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

$runtimeScratch = New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ("vo4-runtime-" + [guid]::NewGuid()))
try {
    Push-Location $runtimeScratch.FullName
    try {
        & (Join-Path $tiny 'tcc.exe') -ar x (Join-Path $tiny 'lib\libtcc1.a')
        if ($LASTEXITCODE -ne 0) { throw 'Could not extract the TCC startup object' }
        Copy-Item -LiteralPath (Join-Path $runtimeScratch.FullName 'crt1.o') -Destination (Join-Path $backend 'lib\crt1.o') -Force
    } finally {
        Pop-Location
    }
} finally {
    Get-ChildItem -LiteralPath $runtimeScratch.FullName -File | Remove-Item
    Remove-Item -LiteralPath $runtimeScratch.FullName
}

$sources = 'main.c', 'compiler.c', 'lexer.c', 'parser.c', 'sema.c', 'emit_c.c', 'native_headers.c', 'native_libraries.c', 'package_manifest.c', 'package_build.c', 'vendor\tomlc17\tomlc17.c' |
    ForEach-Object { Join-Path $PSScriptRoot $_ }
$arguments = @('-std=c99', '-Wall', '-Wl,--dynamicbase', '-o', (Join-Path $destination 'vo4c.exe')) +
    $sources + '-lshell32'
& (Join-Path $tiny 'tcc.exe') @arguments
if ($LASTEXITCODE -ne 0) {
    throw "Could not build vo4c.exe with TCC"
}
