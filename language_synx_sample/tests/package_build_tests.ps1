param([Parameter(Mandatory=$true)][string]$Compiler)
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ("vo4-packages-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $root | Out-Null

function Write-Fixture($relative, $text) {
    $path = Join-Path $root $relative
    $parent = Split-Path -Parent $path
    New-Item -ItemType Directory -Force -Path $parent | Out-Null
    [IO.File]::WriteAllText($path, $text, [Text.UTF8Encoding]::new($false))
}
function Run-Build($directory) {
    Push-Location (Join-Path $root $directory)
    try {
        $ErrorActionPreference = 'Continue'
        $output = & $Compiler build 2>&1
        $status = $LASTEXITCODE
        $ErrorActionPreference = 'Stop'
        return @{ Status = $status; Text = ($output -join "`n") }
    } finally { Pop-Location }
}
function Require-Failure($result, $text) {
    if ($result.Status -eq 0 -or !$result.Text.Contains($text)) {
        throw "Expected build failure containing '$text': $($result.Text)"
    }
}
try {
    Write-Fixture 'app\vo4.toml' "[package]`nname = 'app'`nkind = 'application'`n[dependencies]`nlib = { path = '../lib' }`n"
    Write-Fixture 'app\src\app\main.vo4' 'module app; import lib; void main() { print(lib.value()); }'
    Write-Fixture 'lib\vo4.toml' "[package]`nname = 'lib'`nkind = 'library'`n"
    Write-Fixture 'lib\src\lib\main.vo4' 'module lib; public int64 value() { return 42; }'
    $result = Run-Build 'app'
    $exe = Join-Path $root 'app\build\app.exe'
    if ($result.Status -ne 0 -or !(Test-Path -LiteralPath $exe) -or !$result.Text.Contains($exe)) {
        throw "Application build failed: $($result.Text)"
    }
    $output = & $exe
    if ($LASTEXITCODE -ne 0 -or $output -cne '42') { throw 'Built application returned unexpected output' }
    $old = [IO.File]::ReadAllBytes($exe)
    Write-Fixture 'app\src\app\main.vo4' 'module app; void main() { invalid; }'
    $result = Run-Build 'app'
    Require-Failure $result 'previous executable preserved'
    if ([Convert]::ToBase64String($old) -cne [Convert]::ToBase64String([IO.File]::ReadAllBytes($exe))) {
        throw 'Failed build modified the previous executable'
    }
    Write-Fixture 'app\src\app\main.vo4' 'module app; import lib; void main() { print(lib.value()); }'
    Write-Fixture 'lib\src\app\other.vo4' 'module app;'
    Require-Failure (Run-Build 'app') "module 'app' is visible"
    Remove-Item -LiteralPath (Join-Path $root 'lib\src\app\other.vo4')
    Write-Fixture 'lib\vo4.toml' "[package]`nname = 'lib'`nkind = 'library'`n[dependencies]`napp = { path = '../app' }`n"
    Require-Failure (Run-Build 'app') 'dependency cycle'
    Write-Fixture 'lib\vo4.toml' "[package]`nname = 'lib'`nkind = 'library'`n"
    Require-Failure (Run-Build 'lib') 'standalone library'
    Write-Fixture 'app\vo4.toml' "[package]`nname = 'app'`nkind = 'application'`nentry = '../lib/src/lib/main.vo4'`n"
    Require-Failure (Run-Build 'app') 'entry must be'
    Write-Fixture 'app\vo4.toml' "[package]`nname = 'app'`nkind = 'application'`n"
    $lockPath = Join-Path $root 'app\build\.vo4-build.lock'
    $lock = [IO.File]::Open($lockPath, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    try { Require-Failure (Run-Build 'app') 'cannot lock package build' } finally { $lock.Dispose() }
    Remove-Item -LiteralPath $lockPath -ErrorAction SilentlyContinue
    Write-Fixture 'app\vo4.toml' "[package]`nname = 'app'`nkind = 'application'`nentry = 'src/alternate/start.vo4'`n"
    Write-Fixture 'app\src\alternate\start.vo4' 'module alternate; void main() { print(7); }'
    $result = Run-Build 'app'
    if ($result.Status -ne 0 -or (& $exe) -cne '7') { throw "Entry override failed: $($result.Text)" }
    Write-Fixture 'app\src\alternate\aa.vo4' 'module alternate; #'
    Write-Fixture 'app\src\alternate\start.vo4' 'module alternate; @'
    Require-Failure (Run-Build 'app') 'aa.vo4'
    Remove-Item -LiteralPath (Join-Path $root 'app\src\alternate\aa.vo4')
    Write-Fixture 'app\src\alternate\start.vo4' 'void main() { print(7); }'
    Require-Failure (Run-Build 'app') 'package source requires a module declaration'
    Write-Fixture 'app\vo4.toml' "[package]`nname = 'app'`nkind = 'application'`n[dependencies]`nlib = { path = 'C:\absolute' }`n"
    Require-Failure (Run-Build 'app') 'must have a relative path'
    Write-Fixture 'app\vo4.toml' "[package]`nname = 'app'`nkind = 'application'`n[dependencies]`nwrong = { path = '../lib' }`n"
    Require-Failure (Run-Build 'app') 'must match a library package name'
    Write-Fixture 'app\vo4.toml' "[package]`nname = 'app'`nname = 'again'`nkind = 'application'`n"
    Require-Failure (Run-Build 'app') 'invalid TOML'
    Write-Fixture 'app\vo4.toml' "[package]`nname = 'app'`nkind = 'application'`n[dependencies]`na = { path = '../a' }`nb = { path = '../b' }`n"
    Write-Fixture 'app\src\app\main.vo4' 'module app; import a; import b; void main() { print(a.value() + b.value()); }'
    Write-Fixture 'a\vo4.toml' "[package]`nname = 'a'`nkind = 'library'`n[dependencies]`nfirst = { path = '../first' }`n"
    Write-Fixture 'b\vo4.toml' "[package]`nname = 'b'`nkind = 'library'`n[dependencies]`nsecond = { path = '../second' }`n"
    Write-Fixture 'first\vo4.toml' "[package]`nname = 'first'`nkind = 'library'`n"
    Write-Fixture 'second\vo4.toml' "[package]`nname = 'second'`nkind = 'library'`n"
    Write-Fixture 'a\src\a\a.vo4' 'module a; import helpers; public int64 value() { return helpers.number(); }'
    Write-Fixture 'b\src\b\b.vo4' 'module b; import helpers; public int64 value() { return helpers.number(); }'
    Write-Fixture 'first\src\helpers\main.vo4' 'module helpers; public int64 number() { return 40; }'
    Write-Fixture 'second\src\helpers\main.vo4' 'module helpers; public int64 number() { return 2; }'
    $result = Run-Build 'app'
    if ($result.Status -ne 0 -or (& $exe) -cne '42') { throw "Scoped dependencies failed: $($result.Text)" }
    Write-Fixture 'app\src\app\main.vo4' 'module app; import helpers; void main() { print(helpers.number()); }'
    Require-Failure (Run-Build 'app') "could not resolve module 'helpers'"
    Write-Fixture 'common\vo4.toml' "[package]`nname = 'common'`nkind = 'library'`n"
    Write-Fixture 'common\src\helpers\main.vo4' 'module helpers; public int64 number() { return 21; }'
    $alias = Join-Path $root 'common_alias'
    New-Item -ItemType Junction -Path $alias -Target (Join-Path $root 'common') | Out-Null
    Write-Fixture 'a\vo4.toml' "[package]`nname = 'a'`nkind = 'library'`n[dependencies]`ncommon = { path = '../common' }`n"
    Write-Fixture 'b\vo4.toml' "[package]`nname = 'b'`nkind = 'library'`n[dependencies]`ncommon = { path = '../common_alias' }`n"
    Write-Fixture 'app\src\app\main.vo4' 'module app; import a; import b; void main() { print(a.value() + b.value()); }'
    $result = Run-Build 'app'
    if ($result.Status -ne 0 -or (& $exe) -cne '42') { throw "Shared dependency failed: $($result.Text)" }
    Write-Fixture 'one\vo4.toml' "[package]`nname = 'one'`nkind = 'library'`n"
    Write-Fixture 'two\vo4.toml' "[package]`nname = 'two'`nkind = 'library'`n"
    $srcOne = Join-Path $root 'one\src'
    $srcTwo = Join-Path $root 'two\src'
    New-Item -ItemType Junction -Path $srcOne -Target (Join-Path $root 'common\src') | Out-Null
    New-Item -ItemType Junction -Path $srcTwo -Target (Join-Path $root 'common\src') | Out-Null
    Write-Fixture 'a\vo4.toml' "[package]`nname = 'a'`nkind = 'library'`n[dependencies]`none = { path = '../one' }`n"
    Write-Fixture 'b\vo4.toml' "[package]`nname = 'b'`nkind = 'library'`n[dependencies]`ntwo = { path = '../two' }`n"
    $result = Run-Build 'app'
    if ($result.Status -ne 0 -or (& $exe) -cne '42') { throw "Distinct packages sharing sources failed: $($result.Text)" }
    [IO.Directory]::Delete($srcOne)
    [IO.Directory]::Delete($srcTwo)
    [IO.Directory]::Delete($alias)
    Write-Fixture 'a\vo4.toml' "[package]`nname = 'a'`nkind = 'library'`n[dependencies]`nfirst = { path = '../first' }`n"
    Write-Fixture 'b\vo4.toml' "[package]`nname = 'b'`nkind = 'library'`n[dependencies]`nsecond = { path = '../second' }`n"
    Write-Fixture 'app\src\app\main.vo4' 'module app; import a; import b; void main() { print(a.value() + b.value()); }'
    $outside = Join-Path $root 'outside'
    New-Item -ItemType Directory -Path $outside | Out-Null
    Write-Fixture 'outside\hidden.vo4' 'module escape; public int64 value() { return 1; }'
    $junction = Join-Path $root 'app\src\escape'
    New-Item -ItemType Junction -Path $junction -Target $outside | Out-Null
    Write-Fixture 'app\src\app\main.vo4' 'module app; import escape; void main() { print(escape.value()); }'
    Require-Failure (Run-Build 'app') 'escapes src'
    [IO.Directory]::Delete($junction)
    $unicode = 'm' + [char]0x00E8 + 'o'
    Write-Fixture 'unicode\vo4.toml' "[package]`nname = '$unicode'`nkind = 'application'`n"
    Write-Fixture "unicode\src\$unicode\main.vo4" "module $unicode; void main() { print(9); }"
    $result = Run-Build 'unicode'
    $unicodeExe = Join-Path $root "unicode\build\$unicode.exe"
    if ($result.Status -ne 0 -or !(Test-Path -LiteralPath $unicodeExe) -or (& $unicodeExe) -cne '9') {
        throw "Unicode package failed: $($result.Text)"
    }
    Write-Output 'PASS package builds and failure handling'
} finally {
    Remove-Item -LiteralPath $root -Recurse -Force
}
