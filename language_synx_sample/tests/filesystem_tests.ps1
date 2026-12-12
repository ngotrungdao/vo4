param([Parameter(Mandatory=$true)][string]$Compiler, [Parameter(Mandatory=$true)][string]$Tcc)

$dir = Join-Path (Get-Location) ('filesystem-tests-' + [guid]::NewGuid())
$app = Join-Path $dir 'app'
$source = Join-Path $app 'main.vo4'
$output = Join-Path $dir 'program.c'
$probe = Join-Path $dir 'probe.exe'
$direct = Join-Path $dir 'direct.exe'
$originalFault = $env:VO4_FS_FAULT
Remove-Item Env:\VO4_FS_FAULT -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Path $app -Force | Out-Null
try {
    $program = @'
module app;
import builtin.filesystem as fs;
import filesystem as userfs;
import builtin as userbuilt;
exception FileError { int64 v_value; }
exception Problem { int64 v_value; }
class File {}
string pathArg() { print(111); return "data.txt"; }
int64 offsetArg() { print(222); return 1; }
int64 throwOffset() { throw Problem(7); }
void main() {
    print(userfs.value());
    print(userbuilt.value());
    NativeBuffer s_buffer = new NativeBuffer(3);
    print(fs.readAt("data.txt", s_buffer, 1));
    print(s_buffer[0]);
    print(s_buffer[2]);
    print(fs.readAt("data.txt", s_buffer, 4));
    print(s_buffer[0]);
    print(fs.readAt("data.txt", s_buffer, 5));
    NativeBuffer s_empty = new NativeBuffer(0);
    print(fs.readAt("data.txt", s_empty, 0));
    print(fs.readAt("data.txt", s_empty, 5));
    try { fs.readAt("missing.txt", s_empty, 0); }
    catch (fs.FileError v_emptyError) { print(v_emptyError.v_operation); }
    print(fs.readAt("UNICODEFILE", s_buffer, 0));
    print(s_buffer[0]);
    print(fs.readAt(pathArg(), s_buffer, offsetArg()));
    try { fs.readAt(pathArg(), s_buffer, throwOffset()); }
    catch (Problem v_problem) { print(v_problem.v_value); }
    try { fs.readAt("missing.txt", s_buffer, 0); }
    catch (fs.FileError v_error) { print(v_error.v_operation); print(v_error.v_code > 0); }
    try { fs.readAt("data.txt", s_buffer, -1); }
    catch (fs.FileError v_offsetError) { print(v_offsetError.v_operation); }
    try { fs.readAt(".", s_buffer, 0); }
    catch (fs.FileError v_directoryError) { print(v_directoryError.v_operation); }
}
'@
    $unicodeName = 'caf' + [char]0xE9 + '.txt'
    $program = $program.Replace('UNICODEFILE', $unicodeName)
    [IO.File]::WriteAllText($source, $program, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $dir 'data.txt'), 'abcde', [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $dir $unicodeName), 'z', [Text.UTF8Encoding]::new($false))
    $userModule = Join-Path $dir 'filesystem'
    New-Item -ItemType Directory -Path $userModule | Out-Null
    [IO.File]::WriteAllText((Join-Path $userModule 'main.vo4'),
        'module filesystem; import builtin.filesystem as built; public exception FileError { int64 v_value; } public int64 value() { return 42; }')
    $userBuiltin = Join-Path $dir 'builtin'
    New-Item -ItemType Directory -Path $userBuiltin | Out-Null
    [IO.File]::WriteAllText((Join-Path $userBuiltin 'main.vo4'),
        'module builtin; public int64 value() { return 1; }')
    $result = Invoke-Captured $Compiler @('--emit-c', $source, $output)
    if ($result.Status -ne 0) { throw "Filesystem emission failed: $($result.Text)" }
    $result = Invoke-Captured $Tcc @('-DVO4_RUNTIME_VALIDATE', '-I', $dir, '-o', $probe,
                                    (Join-Path $PSScriptRoot 'filesystem_probe.c'))
    if ($result.Status -ne 0) { throw "Filesystem probe build failed: $($result.Text)" }
    $result = Invoke-Captured $Tcc @('-DVO4_FS_DIRECT_PROBE', '-I', $dir, '-o', $direct,
                                    (Join-Path $PSScriptRoot 'filesystem_probe.c'))
    if ($result.Status -ne 0) { throw "Filesystem input probe build failed: $($result.Text)" }
    Push-Location $dir
    try {
        $result = Invoke-Captured $probe @()
        $expected = "42`n1`n3`n98`n100`n1`n101`n0`n0`n0`nopen`n1`n122`n111`n222`n3`n111`n7`nopen`ntrue`noffset`ntype"
        if ($result.Status -ne 0 -or $result.Text -cne $expected) {
            throw "Filesystem probe failed: $($result.Text)"
        }
        $result = Invoke-Captured $direct @()
        if ($result.Status -ne 0) { throw "Filesystem input probe failed: $($result.Text)" }
        for ($failure = 1; $failure -le 128; $failure++) {
            $result = Invoke-Captured $probe @("$failure")
            if ($result.Status -eq 0 -and $result.Text -ceq $expected) { break }
            if ($result.Status -ne 1 -or
                $result.Text -notmatch 'VO4 (object allocation|native buffer allocation|string allocation|exception storage) failed') {
                throw "Filesystem allocation failure $failure was not cleaned up: $($result.Text)"
            }
        }
        if ($failure -gt 128) { throw 'Filesystem allocation sweep exceeded its limit' }
    } finally { Pop-Location }

    $faultProgram = @'
module app; import builtin.filesystem as fs;
void main() {
    NativeBuffer s_buffer = new NativeBuffer(1);
    try { fs.readAt("data.txt", s_buffer, 0); }
    catch (fs.FileError v_error) {
        print(v_error.v_operation);
        print(v_error.v_code);
        print(v_error.v_closeFailed);
        print(v_error.v_closeCode);
        print(s_buffer[0]);
    }
}
'@
    [IO.File]::WriteAllText($source, $faultProgram, [Text.UTF8Encoding]::new($false))
    $result = Invoke-Captured $Compiler @('--emit-c', $source, $output)
    if ($result.Status -ne 0) { throw "Filesystem fault emission failed: $($result.Text)" }
    $result = Invoke-Captured $Tcc @('-DVO4_RUNTIME_VALIDATE', '-I', $dir, '-o', $probe,
                                    (Join-Path $PSScriptRoot 'filesystem_probe.c'))
    if ($result.Status -ne 0) { throw "Filesystem fault probe build failed: $($result.Text)" }
    $priorFault = $env:VO4_FS_FAULT
    Push-Location $dir
    try {
        $faults = @(
            @{ Name = 'open'; Output = "open`n5`nfalse`n0`n0" },
            @{ Name = 'type'; Output = "type`n5`nfalse`n0`n0" },
            @{ Name = 'nonseekable'; Output = "type`n50`nfalse`n0`n0" },
            @{ Name = 'info'; Output = "type`n5`nfalse`n0`n0" },
            @{ Name = 'seek'; Output = "seek`n5`nfalse`n0`n0" },
            @{ Name = 'read'; Output = "read`n5`nfalse`n0`n123" },
            @{ Name = 'close'; Output = "close`n6`ntrue`n6`n97" },
            @{ Name = 'read-close'; Output = "read`n5`ntrue`n6`n123" }
        )
        foreach ($fault in $faults) {
            $env:VO4_FS_FAULT = $fault.Name
            $result = Invoke-Captured $probe @()
            if ($result.Status -ne 0 -or $result.Text -cne $fault.Output) {
                throw "Filesystem $($fault.Name) failure was incorrect: $($result.Text)"
            }
        }
        $env:VO4_FS_FAULT = 'read-close'
        for ($failure = 1; $failure -le 64; $failure++) {
            $result = Invoke-Captured $probe @("$failure")
            if ($result.Status -eq 0 -and $result.Text -ceq "read`n5`ntrue`n6`n123") { break }
            if ($result.Status -ne 1 -or
                $result.Text -notmatch 'VO4 (object allocation|native buffer allocation|string allocation|exception storage) failed') {
                throw "Filesystem error allocation failure $failure was not cleaned up: $($result.Text)"
            }
        }
        if ($failure -gt 64) { throw 'Filesystem error allocation sweep exceeded its limit' }
    } finally {
        $env:VO4_FS_FAULT = $priorFault
        Pop-Location
    }

    $package = Join-Path $dir 'package'
    $packageApp = Join-Path $package 'src\app'
    $packageUser = Join-Path $package 'src\filesystem'
    $packageBuiltin = Join-Path $package 'src\builtin'
    New-Item -ItemType Directory -Path $packageApp, $packageUser, $packageBuiltin -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $package 'vo4.toml'),
        "[package]`nname = 'app'`nkind = 'application'`n")
    [IO.File]::WriteAllText((Join-Path $packageApp 'main.vo4'), $program, [Text.UTF8Encoding]::new($false))
    [IO.File]::Copy((Join-Path $userModule 'main.vo4'), (Join-Path $packageUser 'main.vo4'))
    [IO.File]::Copy((Join-Path $userBuiltin 'main.vo4'), (Join-Path $packageBuiltin 'main.vo4'))
    Push-Location $package
    try { $result = Invoke-Captured $Compiler @('build') } finally { Pop-Location }
    if ($result.Status -ne 0) { throw "Filesystem package build failed: $($result.Text)" }
    Push-Location $dir
    try {
        $result = Invoke-Captured (Join-Path $package 'build\app.exe') @()
        if ($result.Status -ne 0 -or $result.Text -cne $expected) {
            throw "Filesystem package execution failed: $($result.Text)"
        }
    } finally { Pop-Location }

    $selections = @'
module app; import builtin.filesystem { readAt, FileError };
void main() {
    NativeBuffer s_buffer = new NativeBuffer(1);
    print(readAt("data.txt", s_buffer, 0));
    try { readAt("missing.txt", s_buffer, 0); }
    catch (FileError v_error) { print(v_error.v_operation); }
}
'@
    [IO.File]::WriteAllText($source, $selections)
    $result = Invoke-Captured $Compiler @('--emit-c', $source, $output)
    if ($result.Status -ne 0) { throw "Filesystem selective import failed: $($result.Text)" }
    $result = Invoke-Captured $Tcc @('-DVO4_RUNTIME_VALIDATE', '-I', $dir, '-o', $probe,
                                    (Join-Path $PSScriptRoot 'filesystem_probe.c'))
    if ($result.Status -ne 0) { throw "Filesystem selective probe failed: $($result.Text)" }
    Push-Location $dir
    try {
        $result = Invoke-Captured $probe @()
        if ($result.Status -ne 0 -or $result.Text -cne "1`nopen") {
            throw "Filesystem selective import execution failed: $($result.Text)"
        }
    } finally { Pop-Location }

    [IO.File]::WriteAllText($source, 'module app; import builtin.filesystem; void main() { NativeBuffer s_buffer = new NativeBuffer(1); print(filesystem.readAt("data.txt", s_buffer, 0)); }')
    $result = Invoke-Captured $Compiler @('--emit-c', $source, $output)
    if ($result.Status -ne 0) { throw "Filesystem default import failed: $($result.Text)" }
    $result = Invoke-Captured $Tcc @('-DVO4_RUNTIME_VALIDATE', '-I', $dir, '-o', $probe,
                                    (Join-Path $PSScriptRoot 'filesystem_probe.c'))
    if ($result.Status -ne 0) { throw "Filesystem default import probe failed: $($result.Text)" }
    Push-Location $dir
    try {
        $result = Invoke-Captured $probe @()
        if ($result.Status -ne 0 -or $result.Text -cne '1') {
            throw "Filesystem default import execution failed: $($result.Text)"
        }
    } finally { Pop-Location }

    $rejections = @(
        @{ Call = 'fs.readAt("data.txt", null, 0)'; Error = 'requires a strong NativeBuffer local' },
        @{ Call = 'fs.readAt("data.txt", s_buffer, "bad")'; Error = 'expected int64' },
        @{ Call = 'fs.readAt("data.txt", s_buffer)'; Error = 'too few arguments' },
        @{ Call = 'fs.readAt("data.txt", s_buffer, 0, 1)'; Error = 'too many arguments' }
    )
    foreach ($case in $rejections) {
        $bad = 'module app; import builtin.filesystem as fs; void main() { NativeBuffer s_buffer = new NativeBuffer(1); ' +
               $case.Call + '; }'
        [IO.File]::WriteAllText($source, $bad)
        $result = Invoke-Captured $Compiler @('--emit-c', $source, $output)
        if ($result.Status -eq 0 -or !$result.Text.Contains($case.Error)) {
            throw "Filesystem invalid call was not rejected ($($case.Error)): $($result.Text)"
        }
    }
    Write-Output 'PASS filesystem bounded reads, failures, and cleanup'
} finally {
    $env:VO4_FS_FAULT = $originalFault
    if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
}
