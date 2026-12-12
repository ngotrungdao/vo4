$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$compiler = Join-Path $root 'transpiler/dist/executable/vo4c.exe'
$tcc = Join-Path $root 'transpiler/dist/executable/tcc/tcc.exe'
$scratch = New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ("vo4-tests-" + [guid]::NewGuid()))
$scratchPath = $scratch.FullName
$probeFiles = @()

function Invoke-Captured($path, $arguments) {
    # Windows PowerShell 5.1 represents redirected native stderr as error records.
    $ErrorActionPreference = 'Continue'
    $output = & $path @arguments 2>&1
    return @{ Status = $LASTEXITCODE; Text = ($output -join "`n") }
}

function Invoke-CheckedProgram($path, $arguments, $expectedStatus, $expectedText, [switch]$Unordered) {
    $result = Invoke-Captured $path $arguments
    $actual = $result.Text
    if ($Unordered) {
        $actual = ($actual -split "`n" | Sort-Object) -join "`n"
        $expectedText = ($expectedText -split "`n" | Sort-Object) -join "`n"
    }
    if ($result.Status -ne $expectedStatus -or $actual -cne $expectedText) {
        throw "Unexpected status or output for $path ($($result.Status)): $($result.Text)"
    }
}

$previousEncoding = [Console]::OutputEncoding
try {
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new()
    Push-Location $scratchPath
    try {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'allocation_probe.c') -Destination 'probe.c'
        $probeFiles += 'allocation-accounting-probe.exe'
        & $tcc '-Wl,--dynamicbase' '-DALLOCATION_PROBE_SELF_TEST' -o allocation-accounting-probe.exe probe.c
        if ($LASTEXITCODE) { throw 'Allocation accounting probe build failed' }
        Invoke-CheckedProgram '.\allocation-accounting-probe.exe' @() 0 ''
        $leakCheck = Invoke-Captured '.\allocation-accounting-probe.exe' @('leak')
        if ($leakCheck.Status -ne 98 -or
            !$leakCheck.Text.Contains('live allocation at exit: 7 bytes') -or
            !$leakCheck.Text.Contains('1 blocks, 7 bytes live')) {
            throw "Allocation accounting probe did not detect the intentional leak: $($leakCheck.Text)"
        }
        Write-Output 'PASS allocation accounting detects intentional leaks'
        $manifestProbe = Join-Path $scratchPath 'package-manifest-probe.exe'
        $probeFiles += 'package-manifest-probe.exe'
        & $tcc '-std=c99' -o $manifestProbe `
            (Join-Path $PSScriptRoot 'package_manifest_probe.c') `
            (Join-Path $root 'transpiler\dist\src\package_manifest.c') `
            (Join-Path $root 'transpiler\dist\src\vendor\tomlc17\tomlc17.c')
        if ($LASTEXITCODE) { throw 'Package manifest probe build failed' }
        $manifestResult = Invoke-Captured $manifestProbe @()
        if ($manifestResult.Status -ne 0 -or !$manifestResult.Text.Contains('PASS package manifest schema')) {
            throw "Package manifest probe failed: $($manifestResult.Text)"
        }
        Write-Output 'PASS package manifest schema'
        $compilerSource = Join-Path $root 'transpiler\dist\src'
        $scopeUnits = 'compiler.c', 'lexer.c', 'parser.c', 'sema.c', 'emit_c.c' |
            ForEach-Object { Join-Path $compilerSource $_ }
        $probeFiles += 'package-scope-probe.exe', 'package-scope.exe', 'package-scope.c'
        & $tcc '-std=c99' -o package-scope-probe.exe (Join-Path $PSScriptRoot 'package_scope_probe.c') @scopeUnits
        if ($LASTEXITCODE) { throw 'Package scope probe build failed' }
        Invoke-CheckedProgram '.\package-scope-probe.exe' @('package-scope.c') 0 ''
        & $tcc '-std=c99' -o package-scope.exe package-scope.c
        if ($LASTEXITCODE) { throw 'Package scoped program build failed' }
        Invoke-CheckedProgram '.\package-scope.exe' @() 0 '42'
        $missingScope = Invoke-Captured '.\package-scope-probe.exe' @('package-scope.c', 'missing')
        if ($missingScope.Status -ne 1 -or !$missingScope.Text.Contains("could not resolve module 'b'")) {
            throw "Package scope rejection failed: $($missingScope.Text)"
        }
        Write-Output 'PASS package-scoped module identities'
        & (Join-Path $PSScriptRoot 'package_build_tests.ps1') -Compiler $compiler
        & (Join-Path $PSScriptRoot 'external_declaration_tests.ps1') -Compiler $compiler
        & (Join-Path $PSScriptRoot 'native_header_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'native_library_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'native_pointer_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'native_buffer_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'native_integer_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'native_resource_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'native_string_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'flags_tests.ps1') -Compiler $compiler
        & (Join-Path $PSScriptRoot 'filesystem_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'filesystem_write_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'filesystem_mutation_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'filesystem_directory_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'filesystem_removal_tests.ps1') -Compiler $compiler -Tcc $tcc
        & (Join-Path $PSScriptRoot 'generic_method_package_tests.ps1') -Compiler $compiler
        & (Join-Path $PSScriptRoot 'example_tests.ps1') -Compiler $compiler -Tcc $tcc
        $cases = @(
            @{ Name = 'unsafe_blocks'; Status = 0; Output = "true`ntrue`n42`ntrue`n2"; RuntimeValidation = $true },
            @{ Name = 'enums_basic'; Status = 0; Output = "true`ntrue`ntrue`ntrue`ntrue`ntrue`ntrue`ntrue`n3`n3`ntrue`ntrue`nReady`n8`n42`ntrue`ntrue`ncaught conversion`ntrue" },
            @{ Name = 'flags_basic'; Status = 0; Output = ((@('true') * 4 + @('11','12') + @('true') * 17 + @('invalid','true')) -join "`n") },
            @{ Name = 'enums_exception'; Status = 0; Output = 'true' },
            @{ Name = 'switch_basic'; Status = 0; Output = "true`nsubject evaluated once`ntrue`ngreen`ntrue`ntrue`ntrue`ntrue`ntrue`ntrue`ntrue" },
            @{ Name = 'switch_nested'; Status = 0; Output = "order:42`nchanged`nhome" },
            @{ Name = 'exception_basic'; Status = 0; Output = "7`nproblem`nfinally" },
            @{ Name = 'exception_catch_all'; Status = 0; Output = 'universal catch' },
            @{ Name = 'exception_cleanup'; Status = 0; Output = "9`ntrue" },
            @{ Name = 'exception_finally'; Status = 0; Output = "normal body`nnormal finally`nreturn body`nreturn finally`n4`nexception finally" },
            @{ Name = 'exception_finally_managed_return'; Status = 0; Output = "return finally`nreturned" },
            @{ Name = 'exception_finally_throw'; Status = 0; Output = "VO4 secondary exception in finally: Failure`n1"; Unordered = $true },
            @{ Name = 'exception_nested_finally'; Status = 0; Output = "inner finally`n15`nouter finally" },
            @{ Name = 'exception_rethrow'; Status = 0; Output = '12' },
            @{ Name = 'callable_values'; Status = 0; Output = "42`n42`n30`n30`n-1`n11`n-1`n12"; RuntimeValidation = $true },
            @{ Name = 'static_members'; Status = 0; Output = "root`nroot!`n41`n41`n2`n1`ntrue`ntrue"; RuntimeValidation = $true },
            @{ Name = 'static_initializer_cycle'; Status = 1; Output = 'VO4 static property initialization cycle: Registry.s_root' },
            @{ Name = 'static_initializer_failure'; Status = 1; Output = "13`nVO4 static property initialization previously failed: Registry.s_root"; Unordered = $true },
            @{ Name = 'weak_lifetime'; Status = 0; Output = "10`n10`nnull`ntrue`n99`n10" },
            @{ Name = 'weak_reference_accounting'; Status = 0; Output = ((@('true') * 4) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'weak_scope_release'; Status = 0; Output = 'true'; EmptyBeforeCallocAfter = 2 },
            @{ Name = 'weak_scope_live_owner'; Status = 0; Output = "42`n42`n42"; OnlyOwnerBeforeWeakAfter = 2 },
            @{ Name = 'weak_cleanup'; Status = 0; Output = "true`ntrue`n2`ntrue`n3`n0" },
            @{ Name = 'strong_scope_cleanup'; Status = 0; Output = ((@('true') * 17) -join "`n"); EmptyBeforeCallocAfter = 37 },
            @{ Name = 'embedded_lifetime'; Status = 0; Output = "true`n7`ntrue`n12`ntrue`ntrue`ntrue" },
            @{ Name = 'embedded_list'; Status = 0; Output = "41`ntrue`n42`ntrue`ntrue`ntrue" },
            @{ Name = 'memory_lifetime_randomized'; Status = 0; Output = "1`ntrue`n17`ntrue`n103`ntrue`n20261210`ntrue`n2147483646`ntrue"; AllocationLimit = 4096 },
            @{ Name = 'list_iteration'; Status = 0; Output = "5`n7`n5`n7`ntrue`n5`ntrue" },
            @{ Name = 'list_iteration_mutation'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_iteration_append'; Status = 1; Output = "1`nVO4 cannot structurally modify a list during iteration"; Unordered = $true },
            @{ Name = 'value_lists'; Status = 0; Output = "9`n7`n9`n9`nmissing`nnone`nentry:7`nentry:7`nname:1`nchanged:2`nexpired`nexpired" },
            @{ Name = 'list_join'; Status = 0; Output = ((@('true') * 15) -join "`n") },
            @{ Name = 'list_clear'; Status = 0; Output = ((@('true') * 11) -join "`n") },
            @{ Name = 'list_clear_value_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_clear_weak_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_clear_embedded_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_insert'; Status = 0; Output = ((@('true') * 7) -join "`n") },
            @{ Name = 'list_insert_bounds'; Status = 1; Output = 'VO4 list index out of bounds' },
            @{ Name = 'list_insert_revalidate'; Status = 1; Output = 'VO4 list index out of bounds' },
            @{ Name = 'list_insert_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'embedded_list_insert'; Status = 0; Output = ((@('true') * 7) -join "`n") },
            @{ Name = 'embedded_list_insert_bounds'; Status = 1; Output = 'VO4 list index out of bounds' },
            @{ Name = 'embedded_list_insert_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'embedded_list_insert_commit_fault'; Status = 1; Output = "staged:value:child`nVO4 list index out of bounds"; Unordered = $true },
            @{ Name = 'list_replace'; Status = 0; Output = ((@('true') * 8) -join "`n") },
            @{ Name = 'list_replace_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_replace_commit_fault'; Status = 1; Output = "child:allocated`nVO4 list index out of bounds"; Unordered = $true },
            @{ Name = 'list_replace_bounds'; Status = 1; Output = 'VO4 list index out of bounds' },
            @{ Name = 'list_reserve'; Status = 0; Output = ((@('true') * 13) -join "`n") },
            @{ Name = 'list_reserve_negative'; Status = 1; Output = 'VO4 list limit exceeded' },
            @{ Name = 'list_reserve_overflow'; Status = 1; Output = 'VO4 list limit exceeded' },
            @{ Name = 'list_search'; Status = 0; Output = ((@('true') * 15) -join "`n") },
            @{ Name = 'list_identity_search'; Status = 0; Output = ((@('true') * 14) -join "`n") },
            @{ Name = 'list_remove'; Status = 0; Output = ((@('true') * 15) -join "`n") },
            @{ Name = 'list_remove_value_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_remove_weak_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_remove_embedded_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_last_index'; Status = 0; Output = ((@('true') * 12) -join "`n") },
            @{ Name = 'list_remove_all'; Status = 0; Output = ((@('true') * 14) -join "`n") },
            @{ Name = 'list_remove_all_value_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_remove_all_weak_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_remove_all_embedded_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration' },
            @{ Name = 'list_stress_shared_targets'; Status = 0; Output = ((@('true') * 8) -join "`n") },
            @{ Name = 'list_stress_value_aliases'; Status = 0; Output = ((@('true') * 6) -join "`n") },
            @{ Name = 'list_stress_nested_owners'; Status = 0; Output = ((@('true') * 7) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'list_stress_cross_subtrees'; Status = 0; Output = ((@('true') * 5) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'list_stress_nested_iteration'; Status = 0; Output = ((@('true') * 5) -join "`n") },
            @{ Name = 'list_stress_nested_iteration_fault'; Status = 1; Output = 'VO4 cannot structurally modify a list during iteration'; SweepFaults = $true },
            @{ Name = 'list_stress_constructor_fault'; Status = 1; Output = 'VO4 integer arithmetic error'; SweepFaults = $true },
            @{ Name = 'list_stress_revalidated_index_fault'; Status = 1; Output = 'VO4 list index out of bounds'; SweepFaults = $true },
            @{ Name = 'list_stress_reserved_index_fault'; Status = 1; Output = 'VO4 list index out of bounds'; SweepFaults = $true },
            @{ Name = 'value_maps'; Status = 0; Output = ((@('true') * 13) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'value_map_duplicate'; Status = 1; Output = 'VO4 duplicate map key'; SweepFaults = $true },
            @{ Name = 'value_map_iteration_mutation'; Status = 1; Output = 'VO4 cannot structurally modify a map during iteration'; SweepFaults = $true },
            @{ Name = 'weak_maps'; Status = 0; Output = ((@('true') * 11) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'weak_map_prune_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a map during iteration'; SweepFaults = $true },
            @{ Name = 'embedded_maps'; Status = 0; Output = ((@('true') * 8) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'embedded_map_constructor_fault'; Status = 1; Output = 'VO4 integer arithmetic error'; SweepFaults = $true },
            @{ Name = 'embedded_map_reentrant_fault'; Status = 1; Output = 'VO4 cannot structurally modify a map during element construction'; SweepFaults = $true },
            @{ Name = 'embedded_map_duplicate'; Status = 1; Output = 'VO4 duplicate map key'; SweepFaults = $true },
            @{ Name = 'embedded_map_missing'; Status = 1; Output = 'VO4 map key does not exist'; SweepFaults = $true },
            @{ Name = 'embedded_map_replace_iteration'; Status = 1; Output = 'VO4 cannot structurally modify a map during iteration'; SweepFaults = $true },
            @{ Name = 'map_pair_values'; Status = 0; Output = ((@('true') * 5) -join "`n") },
            @{ Name = 'map_pair_weak'; Status = 0; Output = ((@('true') * 6) -join "`n") },
            @{ Name = 'map_pair_embedded'; Status = 0; Output = ((@('true') * 5) -join "`n") },
            @{ Name = 'map_pair_values_fault'; Status = 1; Output = 'VO4 integer arithmetic error'; SweepFaults = $true },
            @{ Name = 'map_pair_weak_fault'; Status = 1; Output = 'VO4 integer arithmetic error'; SweepFaults = $true },
            @{ Name = 'map_pair_embedded_fault'; Status = 1; Output = 'VO4 cannot structurally modify a map during iteration'; SweepFaults = $true },
            @{ Name = 'map_stress_order_churn'; Status = 0; Output = ((@('true') * 18) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'map_stress_shared_collections'; Status = 0; Output = ((@('true') * 10) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'map_stress_shared_collections_fault'; Status = 1; Output = 'VO4 cannot structurally modify a map during iteration'; SweepFaults = $true },
            @{ Name = 'generic_values'; Status = 0; Output = ((@('true') * 12) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'generic_inference'; Status = 0; Output = ((@('true') * 20) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'generic_methods'; Status = 0; Output = "42`nitem:7`nstatic`ntrue`nnamed`ntrue`ntrue`ntrue`nstatic:12`n9`n-1`nfixed`nrecursive:2`n-1`ninherited`n3`nvalue:4`nafter`n8`nswitch`n9`nswitch" },
            @{ Name = 'generic_method_receivers'; Status = 0; Output = "original:1`nreplacement`nvalue:2`nupdated" },
            @{ Name = 'generic_method_exception'; Status = 0; Output = 'failed:item:7' },
            @{ Name = 'generic_type_methods'; Status = 0; Output = "first:1`n2`n7`n9`n9`n7`nstatic`n3`ninitialized`nvalue`n4`n10`ntrue`ntrue`ndone:5`nupdated`n17`npair`ntrue`noriginal:6`nreplacement" },
            @{ Name = 'generic_type_method_exception'; Status = 0; Output = "failed:item:7`njob:item:8" },
            @{ Name = 'generic_inferred_string_fault'; Status = 1; Output = 'VO4 integer arithmetic error'; SweepFaults = $true },
            @{ Name = 'generic_weak'; Status = 0; Output = ((@('true') * 12) -join "`n") },
            @{ Name = 'generic_weak_scope'; Status = 0; Output = 'true'; EmptyBeforeCallocAfter = 2 },
            @{ Name = 'generic_weak_temporary'; Status = 0; Output = "true`ntrue"; OnlyOwnerBeforeWeakAfter = 2 },
            @{ Name = 'generic_weak_fault'; Status = 1; Output = 'VO4 integer arithmetic error'; SweepFaults = $true },
            @{ Name = 'generic_weak_fields'; Status = 0; Output = ((@('true') * 8) -join "`n") },
            @{ Name = 'generic_weak_field_owner_first'; Status = 0; Output = "true`ntrue"; OnlyOwnerBeforeWeakAfter = 3 },
            @{ Name = 'generic_weak_field_target_first'; Status = 0; Output = 'true'; EmptyBeforeCallocAfter = 3 },
            @{ Name = 'generic_weak_field_constructor_fault'; Status = 1; Output = 'VO4 integer arithmetic error'; SweepFaults = $true },
            @{ Name = 'managed_structs'; Status = 0; Output = ((@('true') * 11) -join "`n"); AllocationLimit = 256 },
            @{ Name = 'managed_struct_collections'; Status = 0; Output = ((@('true') * 6) -join "`n"); AllocationLimit = 256 },
            @{ Name = 'managed_nested_collection_cleanup'; Status = 0; Output = ((@('true') * 6) -join "`n"); CollectionCleanupProbe = $true; AllocationLimit = 256 },
            @{ Name = 'managed_nested_collection_replacement'; Status = 0; Output = ((@('true') * 4) -join "`n"); CollectionReplacementProbe = $true },
            @{ Name = 'managed_struct_scope_fallthrough'; Sources = @('managed_struct_scope/fallthrough.vo4', 'managed_struct_scope/types.vo4'); Status = 0; Output = 'true'; EmptyBeforeCallocAfter = 3 },
            @{ Name = 'managed_struct_scope_break'; Sources = @('managed_struct_scope/break.vo4', 'managed_struct_scope/types.vo4'); Status = 0; Output = 'true'; EmptyBeforeCallocAfter = 3 },
            @{ Name = 'managed_struct_scope_continue'; Sources = @('managed_struct_scope/continue.vo4', 'managed_struct_scope/types.vo4'); Status = 0; Output = 'true'; EmptyBeforeCallocAfter = 3 },
            @{ Name = 'managed_struct_scope_early_return'; Sources = @('managed_struct_scope/early_return.vo4', 'managed_struct_scope/types.vo4'); Status = 0; Output = 'true'; EmptyBeforeCallocAfter = 3 },
            @{ Name = 'generic_structs'; Status = 0; Output = ((@('true') * 11) -join "`n") },
            @{ Name = 'generic_struct_copy'; Sources = @('../47_generic_structs/main.vo4'); Status = 0; Output = "3`n42"; NoAllocations = $true },
            @{ Name = 'generic_embedded_classes'; Status = 0; Output = ((@('true') * 5) -join "`n") },
            @{ Name = 'generic_embedded_scope'; Status = 0; Output = 'true'; EmptyBeforeCallocAfter = 3 },
            @{ Name = 'generic_embedded_child_fault'; Status = 1; Output = 'VO4 integer arithmetic error'; SweepFaults = $true },
            @{ Name = 'generic_embedded_owner_fault'; Status = 1; Output = 'VO4 integer arithmetic error'; SweepFaults = $true },
            @{ Name = 'generic_string_fault'; Status = 1; Output = 'VO4 integer arithmetic error'; SweepFaults = $true },
            @{ Name = 'generic_modules'; Sources = @('modules/generic_app/main.vo4'); Status = 0; Output = "true`ntrue`ntrue`ntrue`ntrue" },
            @{ Name = 'generic_method_modules'; Sources = @('modules/generic_method_app/main.vo4'); Status = 0; Output = "module`n7`nitem:8`ngeneric`n9`nstruct" },
            @{ Name = 'sets'; Status = 0; Output = ((@('true') * 16) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'set_iteration_fault'; Status = 1; Output = 'VO4 cannot structurally modify a set during iteration'; SweepFaults = $true },
            @{ Name = 'set_destination_iteration_fault'; Status = 1; Output = 'VO4 cannot structurally modify a set during iteration'; SweepFaults = $true },
            @{ Name = 'set_stress_union_aliases'; Status = 0; Output = ((@('true') * 4) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'set_stress_intersection_aliases'; Status = 0; Output = ((@('true') * 4) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'set_stress_difference_aliases'; Status = 0; Output = ((@('true') * 4) -join "`n"); AllocationLimit = 128 },
            @{ Name = 'weak_lists'; Status = 0; Output = "4`ntrue`n8`n8`n3`n8`n8`n1`n8" },
            @{ Name = 'weak_list_auto_cleanup'; Status = 0; Output = "true`n-1`n9`n3`n9`ntrue`n3`n9`n1" },
            @{ Name = 'string_values'; Status = 0; Output = "true`nold:5|new:7`nold:5`nnew:7`ngone`n1234567890123456789012345678901old:5true`nfalse" },
            @{ Name = 'string_fault'; Status = 1; Output = 'VO4 integer arithmetic error' },
            @{ Name = 'string_operations'; Status = 0; Output = (@(("Ch{0}o B{1}nh" -f [char]0xe0, [char]0xec), 'true', 'true', 'true', 'false', '5', '4', '2', '4', '1', 'true', 'true', 'true', '0', '0', 'Hello', 'true', 'bba', ("|B|{0}|n|h|" -f [char]0xec), 'x', 'keep', 'trim', '117', ("Ch{0}o B{1}nh!!!" -f [char]0xe0, [char]0xec), 'true', 'true', '4') -join "`n") },
            @{ Name = 'string_queries'; Status = 0; Output = "true`ntrue`ntrue`n5`n4"; NoAllocations = $true },
            @{ Name = 'string_search_and_transform'; Status = 0; Output = (@('1', '7', '-1', '-1', '0', '11', 'true', 'false', 'false', 'true', 'false', 'false', '12', '2', '1', '-1', '1', '0', 'true', 'true', 'true', 'true', 'true', 'true', 'true', 'true', 'bbaa', 'aaaa', 'bbbb', 'true', 'true', '|', 'true', 'true', '12', '24') -join "`n") },
            @{ Name = 'string_repeat_fault'; Status = 1; Output = 'VO4 string repeat count must be nonnegative' },
            @{ Name = 'unicode_case'; Status = 0; Output = ((@('true') * 24) -join "`n") },
            @{ Name = 'unicode_case_queries'; Status = 0; Output = "true`ntrue`ntrue"; NoAllocations = $true },
            @{ Name = 'string_slice'; Status = 0; Output = ((@('true') * 8) -join "`n") },
            @{ Name = 'string_slice_negative'; Status = 1; Output = 'VO4 string slice bounds out of range' },
            @{ Name = 'string_slice_reversed'; Status = 1; Output = 'VO4 string slice bounds out of range' },
            @{ Name = 'string_slice_past_end'; Status = 1; Output = 'VO4 string slice bounds out of range' },
            @{ Name = 'string_slice_empty_past_end'; Status = 1; Output = 'VO4 string slice bounds out of range' },
            @{ Name = 'class_methods'; Status = 0; Output = "node:5`nchild:7`ntrue`nskipped`nrevalidated" },
            @{ Name = 'method_fault'; Status = 1; Output = 'VO4 integer arithmetic error' },
            @{ Name = 'constructors'; Status = 0; Output = "dog:root`ndog:child`ntrue`ndog:new`ntrue`ndog:child" },
            @{ Name = 'constructor_fault'; Status = 1; Output = "dog:1`nVO4 integer arithmetic error"; Unordered = $true },
            @{ Name = 'inheritance'; Status = 0; Output = "8`nbase:3`nleaf:3`nchild:4`ntrue" },
            @{ Name = 'inheritance_fault'; Status = 1; Output = "derived:base:ok`nVO4 integer arithmetic error"; Unordered = $true },
            @{ Name = 'virtual_methods'; Status = 0; Output = "base:Rex:live`ndog:base:Rex:source:Dot:weak`ncat:sibling`nexpired" },
            @{ Name = 'abstract_interfaces'; Status = 0; Output = "P:2`nP:2`npup:P:2:base`npup:P:2:argument`nskipped`ntrue`nplain:argument" },
            @{ Name = 'receiver_lifetime'; Status = 0; Output = "node:4`n5`nnode:4`nexpired`ntrue" },
            @{ Name = 'nullable_values'; Status = 0; Output = "true`ntrue`n9`nfalse`n2.5`n1.5`ntrue`ntrue`ntrue`nname:4`nname:4`ntrue`ntrue`nentry:5`n0`ntrue`nexpired" },
            @{ Name = 'nullable_string_fault'; Status = 1; Output = 'VO4 integer arithmetic error' },
            @{ Name = 'struct_values'; Status = 0; Output = "true`ntrue`ntrue`n7`n4`ntrue`ntrue`ntrue`n1"; NoAllocations = $true },
            @{ Name = 'struct_class_field'; Status = 0; Output = "6`n7`ntrue" },
            @{ Name = 'struct_methods'; Status = 0; Output = "0`n12`n10`n12`ntrue`n7"; NoAllocations = $true },
            @{ Name = 'struct_method_snapshot'; Status = 0; Output = "6`n52" },
            @{ Name = 'struct_constructor_fault'; Status = 1; Output = 'VO4 integer arithmetic error' },
            @{ Name = 'multifile'; Sources = @('multifile/main.vo4', 'multifile/library.vo4'); Status = 0; Output = "4`n9`n4`n3`n2`n123`ntrue`nfalse`n10`n10" },
            @{ Name = 'modules'; Sources = @('modules/app/main.vo4'); Status = 0; Output = "42`n11`n20`n9`n42`nvalue:8" },
            @{ Name = 'import_styles'; Sources = @('modules/import_styles/main.vo4'); Status = 0; Output = "19`n42`n42`n8`nvalue:10`n30" },
            @{ Name = 'recursive_cleanup'; Status = 1; Output = 'VO4 integer arithmetic error' },
            @{ Name = 'list_bounds_fault'; Status = 1; Output = 'VO4 list index out of bounds' },
            @{ Name = 'weak_fault'; Status = 1; Output = 'VO4 integer arithmetic error' }
            @{ Name = 'cleanup_discard_weak_rhs'; Status = 0; Output = "true`n17" },
            @{ Name = 'cleanup_discard_list_constructor'; Status = 0; Output = "child:0`ntrue" }
        )
        foreach ($case in $cases) {
            $files = if ($case.Sources) { $case.Sources } else { $case.Name + '.vo4' }
            $sources = @($files | ForEach-Object { Join-Path $PSScriptRoot $_ })
            & $compiler --emit-c @sources program.c
            if ($LASTEXITCODE) { throw "VO4 compilation failed for $($case.Name)" }
            $defines = @()
            if ($case.CollectionCleanupProbe) {
                $defines += '-DCOLLECTION_CLEANUP_PROBE'
            }
            if ($case.CollectionReplacementProbe) {
                Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'collection_replacement_probe.h') -Destination 'collection_replacement_probe.h'
                $defines += '-DCOLLECTION_REPLACEMENT_PROBE'
            }
            if ($case.RuntimeValidation) {
                $defines += '-DVO4_RUNTIME_VALIDATE'
            }
            if ($case.EmptyBeforeCallocAfter) {
                $defines += "-DEXPECT_EMPTY_BEFORE_CALLOC_AFTER=$($case.EmptyBeforeCallocAfter)"
            }
            if ($case.OnlyOwnerBeforeWeakAfter) {
                $defines += "-DEXPECT_ONLY_OWNER_BEFORE_WEAK_AFTER=$($case.OnlyOwnerBeforeWeakAfter)"
            }
            $probeName = "probe-$($case.Name).exe"
            $probePath = Join-Path $scratchPath $probeName
            $probeFiles += $probeName
            & $tcc '-Wl,--dynamicbase' @defines -o $probeName probe.c
            if ($LASTEXITCODE) { throw "Allocation probe build failed for $($case.Name)" }
            Invoke-CheckedProgram $probePath @() $case.Status $case.Output -Unordered:([bool]$case.Unordered)

            if ($case.Status -eq 0 -or $case.SweepFaults) {
                $limit = if ($case.AllocationLimit) { $case.AllocationLimit } else { 64 }
                for ($failure = 1; $failure -le $limit; $failure++) {
                    $result = Invoke-Captured $probePath @($failure)
                    if ($case.Status -eq 0 -and $result.Status -eq 0) { break }
                    if ($case.SweepFaults -and $result.Status -eq $case.Status -and $result.Text -ceq $case.Output) { break }
                    if ($result.Status -ne 1 -or $result.Text -notmatch '(?m)^VO4 ((embedded )?object allocation|embedded list allocation|map allocation|set allocation|weak handle acquisition|string allocation|exception storage) failed$') {
                        throw "Unexpected result injecting allocation failure $failure into $($case.Name): $($result.Text)"
                    }
                }
                if ($failure -gt $limit) { throw "Allocation sweep exceeded its limit for $($case.Name)" }
                if ($case.NoAllocations -and $failure -ne 1) { throw "Unexpected allocation in $($case.Name)" }
                Write-Output "PASS $($case.Name), including $($failure - 1) allocation failures"
            } else {
                Write-Output "PASS $($case.Name)"
            }
        }

        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'embedded_probe.h') -Destination 'embedded_probe.h'
        $probeFiles += 'embedded-probe.exe'
        & $tcc '-Wl,--dynamicbase' -DEMBEDDED_PROBE -o embedded-probe.exe probe.c
        if ($LASTEXITCODE) { throw 'Embedded runtime probe build failed' }
        Invoke-CheckedProgram '.\embedded-probe.exe' @() 0 ''
        Write-Output 'PASS list runtime cleanup, including clear and target expiration'

        $mapSource = Join-Path $PSScriptRoot 'value_maps.vo4'
        & $compiler --emit-c $mapSource program.c
        if ($LASTEXITCODE) { throw 'VO4 compilation failed for the map runtime probe' }
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'map_probe.h') -Destination 'map_probe.h'
        $probeFiles += 'map-probe.exe'
        & $tcc '-Wl,--dynamicbase' -DMAP_PROBE -o map-probe.exe probe.c
        if ($LASTEXITCODE) { throw 'Map runtime probe build failed' }
        $mapProbe = Invoke-Captured '.\map-probe.exe' @()
        if ($mapProbe.Status -ne 0 -or
            $mapProbe.Text -notmatch '^PASS 768 forced-collision map operations, \d+ entry allocation failures, and \d+ growth failures\nPASS 1024 forced-collision set operations and \d+ aliased set-operation allocation failures$') {
            throw "Map runtime probe failed ($($mapProbe.Status)): $($mapProbe.Text)"
        }
        Write-Output $mapProbe.Text
        Write-Output 'PASS map collisions, ordered rehash, allocation rollback, and cleanup'

        $managedSource = Join-Path $PSScriptRoot 'managed_structs.vo4'
        & $compiler --emit-c $managedSource program.c
        if ($LASTEXITCODE) { throw 'VO4 compilation failed for the managed struct copy probe' }
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'managed_struct_probe.h') -Destination 'managed_struct_probe.h'
        $probeFiles += 'managed-struct-probe.exe'
        & $tcc '-Wl,--dynamicbase' -DMANAGED_STRUCT_PROBE -o managed-struct-probe.exe probe.c
        if ($LASTEXITCODE) { throw 'Managed struct copy probe build failed' }
        Invoke-CheckedProgram '.\managed-struct-probe.exe' @() 0 ''
        Write-Output 'PASS managed struct copy rollback preserves source and destination at both allocation failures'

        $compilerSource = Join-Path $root 'transpiler/dist/src'
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'compiler_cleanup_probe.h') -Destination 'compiler_cleanup_probe.h'
        $units = 'lexer.c', 'parser.c', 'sema.c', 'emit_c.c' | ForEach-Object { Join-Path $compilerSource $_ }
        $probeFiles += 'compiler-probe.exe'
        & $tcc '-Wl,--dynamicbase' -DCOMPILER_PROBE -I $compilerSource -o compiler-probe.exe probe.c @units
        if ($LASTEXITCODE) { throw 'Compiler cleanup probe build failed' }
        $inputs = 'struct_class_field', 'reject_cleanup_unterminated', 'reject_struct_recursive', 'reject_receiver_after_call' |
            ForEach-Object { Join-Path $PSScriptRoot ($_ + '.vo4') }
        & .\compiler-probe.exe @inputs
        if ($LASTEXITCODE) { throw "Compiler cleanup probe failed ($LASTEXITCODE)" }
        $genericInputs = 'generic_inferred_string_fault', 'reject_generic_inference', 'reject_generic_inference_conflict', 'reject_generic_value_argument', 'reject_generic_type_count' |
            ForEach-Object { Join-Path $PSScriptRoot ($_ + '.vo4') }
        & .\compiler-probe.exe @genericInputs
        if ($LASTEXITCODE) { throw "Generic compiler cleanup probe failed ($LASTEXITCODE)" }
        $weakGenericInputs = 'generic_weak_fault', 'reject_generic_object_value', 'reject_generic_object_conflict' |
            ForEach-Object { Join-Path $PSScriptRoot ($_ + '.vo4') }
        & .\compiler-probe.exe @weakGenericInputs
        if ($LASTEXITCODE) { throw "Weak generic compiler cleanup probe failed ($LASTEXITCODE)" }

        $rejections = @{
            reject_unsafe_scope = "unknown variable 'v_hidden'"
            reject_unsafe_no_block = "expected '{'"
            reject_generic_inference = "cannot infer type arguments for 'identity'"
            reject_generic_inference_conflict = "conflicting inferred types string and bool for 'first'"
            reject_generic_inference_result = "cannot infer type arguments for 'default_value'"
            reject_generic_type_count = "wrong number of type arguments to 'identity'"
            reject_generic_value_argument = 'expected int64, got string'
            reject_generic_class_type = "generic type argument 'Note' must be a defined value type"
            reject_generic_weak_parameter = "generic function parameter 'w_note' must be a value"
            reject_generic_struct_managed_type = "generic type argument 'Label' must be an unmanaged value"
            reject_generic_struct_weak_field = "struct field 'w_note' requires a primitive, string, supported nullable, or struct value"
            reject_generic_struct_string_type = "type argument for 'T' must be an unmanaged value"
            reject_generic_struct_nullable_string_type = "type argument for 'T' must be an unmanaged value"
            reject_generic_struct_recursive = 'recursive inline struct'
            reject_generic_struct_mismatch = 'expected Pair'
            reject_generic_class_prefix = "object type parameter 'T' requires a w_ or e_ field"
            reject_generic_weak_field_type = "expected weak reference to 'Note', got 'Other'"
            reject_generic_class_value = "type argument for 'T' must be a class"
            reject_generic_class_constructor = 'constructor must match class'
            reject_generic_object_prefix = "object type parameter 'T' requires a w_ or _w_ parameter"
            reject_generic_object_value = "type argument for 'T' must be a class"
            reject_generic_object_struct = "struct 'Point' is a value and cannot be used as an object reference"
            reject_generic_object_null = "cannot infer type arguments for 'expired'"
            reject_generic_object_conflict = "conflicting inferred class types Note and Other for 'absent'"
            reject_map_key = "type 'Point' is not a supported map key"
            reject_weak_map_value_type = "expected weak reference to 'Note', got 'Other'"
            reject_embedded_map_assignment = 'embedded map elements require insert or replace with a constructor'
            reject_strong_field = "object field 's_child' requires w_ or e_"
            reject_strong_parameter = "object parameter 's_node' requires w_"
            reject_weak_method_dot = "use '?.' for this method call"
            reject_owner_return_value = "strong owner 's_node' can only be used for field access"
            reject_generic_owner_argument = "strong owner 's_node' can only be used for field access"
            reject_exception_object_field = "exception field 'w_node' must be a primitive, string, or enum value"
            reject_instance_static_method = "static method 'value' must be called on its class"
            reject_class_instance_method = "instance method 'value' requires an object receiver"
            reject_static_strong_reassignment = "cannot reassign static strong property 's_root'"
            reject_static_virtual_method = 'static methods cannot be abstract, virtual, or overrides'
            reject_set_element_type = "type 'float64' is not a supported set element"
            reject_strong_closure_capture = "closure cannot capture strong owner 's_node'; capture a weak reference"
            reject_return_closure_owner = "capturing closure owner 's_callback' cannot be returned"
            reject_set_index = 'set elements are accessed with contains() or for-in'
            reject_list_pair_iteration = 'key/value for-in requires a map'
            reject_map_pair_type = 'for-in value binding must match the map value type'
            reject_list_join_type = 'join requires List<string>'
            reject_list_search_weak = "expected weak reference to 'Item', got 'Other'"
            reject_list_search_type = 'expected int64, got string'
            reject_list_join_separator = 'expected string, got int64'
            reject_list_insert_embedded = 'embedded list insertAt expects an index and new Note(...)'
            reject_embedded_add_existing = 'embedded list add expects new Note(...)'
            reject_embedded_add_wrong_class = "embedded list add requires a constructor for 'Note'"
            reject_nullable_string_method = 'expected non-null string, got nullable string'
            reject_string_method_arity = "string method 'replaceAll' expects 2 argument(s)"
            reject_string_repeat_type = 'expected int64, got string'
            reject_weak_list_element = "expected weak reference to 'Item', got 'Other'"
            reject_value_list_element = 'expected int64, got string'
            reject_list_iteration_type = 'for-in binding must match the list element type'
            reject_list_iteration_prefix = 'for-in element requires a matching v_ or w_ binding'
            reject_weak_dot = "use '?.' for weak field access"
            reject_weak_type = ("expected weak reference to 'Ch{0}', got 'M{1}o'" -f [char]0xF3, [char]0xE8)
            reject_nullable = 'expected non-null int64, got nullable int64'
            reject_owner_reassignment = ("cannot reassign strong owner 's_n{0}t'" -f [char]0xFA)
            reject_embedded_transfer = "embedded field 'e_child' requires new Node() or null"
            reject_embedded_dot = "use '?.' for embedded field access"
            reject_list_index_assignment = 'embedded list elements cannot be assigned'
            reject_this_dot = "use '?.' for weak field access"
            reject_private_method = "method '_update' is private"
            reject_nullable_method = 'expected non-null int64, got nullable int64'
            reject_constructor_this_escape = "constructor 'this' cannot escape"
            reject_constructor_method = "constructor 'this' cannot call instance methods"
            reject_constructor_arity = "too few arguments to 'constructor'"
            reject_constructor_weak_this = "use '.' for strong field access"
            reject_inheritance_cycle = 'inheritance cycle'
            reject_late_super = 'super(...) must be the first statement of a derived constructor'
            reject_missing_super_arguments = 'derived constructor must call super(...) with arguments'
            reject_inherited_private = "field '_v_secret' is private"
            reject_protected_field = "field 'v_secret' is protected"
            reject_protected_method = "method 'update' is protected"
            reject_nonvirtual_override = "method 'value' has no virtual base method to override"
            reject_override_signature = "override 'value' must match the base signature"
            reject_override_visibility = "override 'update' must preserve base visibility"
            reject_missing_override = 'virtual overrides require override'
            reject_abstract_new = "cannot construct abstract class 'Animal'"
            reject_missing_abstract_override = "class 'Dog' must implement abstract method 'speak'"
            reject_missing_interface_method = "class 'Dog' must implement 'Speaker.speak'"
            reject_interface_signature = "method 'speak' must be public and match interface 'Speaker'"
            reject_interface_protected = "method 'speak' must be public and match interface 'Speaker'"
            reject_interface_new = "cannot construct interface 'Speaker'"
            reject_structural_interface = "expected weak reference to 'Speaker', got 'Dog'"
            reject_receiver_after_call = 'expected non-null string, got nullable string'
            reject_receiver_after_branch = 'expected non-null string, got nullable string'
            reject_nullable_unwrap = 'expected non-null int64, got nullable int64'
            reject_nullable_prefix = "value name 'w_text' requires v_ or _v_"
            reject_struct_weak_reference = "struct 'Point' is a value and cannot be used as an object reference"
            reject_struct_weak_field = "struct field 'w_node' requires a primitive, string, supported nullable, or struct value"
            reject_struct_recursive = 'recursive inline struct'
            reject_struct_temporary_write = 'struct field assignment requires a mutable local'
            reject_struct_this_escape = "struct 'this' cannot escape"
            reject_struct_mutating_temporary = 'struct field assignment requires a mutable local'
            reject_struct_mutating_weak_field = 'struct field assignment requires a mutable local'
            reject_struct_custom_constructor_arity = "too many arguments to 'constructor'"
            reject_exception_rethrow = 'rethrow is only permitted inside a catch clause'
            reject_exception_field_write = 'exception fields are immutable'
            reject_exception_non_exception_catch = "catch type 'Note' is not an exception"
            reject_cleanup_unterminated = 'unterminated block comment'
            reject_duplicate_arity = "duplicate function 'choose' with 1 parameters"
            reject_unknown_named_argument = "unknown named argument 'v_other' to 'score'"
            reject_duplicate_named_argument = "duplicate argument 'v_points' to 'score'"
            reject_missing_named_argument = "missing named argument 'v_points' to 'score'"
            reject_enum_overflow = 'enum member value does not fit its backing type'
            reject_enum_duplicate = 'duplicate enum value'
            reject_enum_implicit_conversion = 'expected State, got int64'
            reject_enum_builtin_override = "enum method 'count' conflicts with a built-in method"
            reject_switch_nonexhaustive = "non-exhaustive switch expression for enum 'State'"
            reject_switch_nested_type = 'struct pattern type does not match the switch value'
            reject_switch_nested_arity = "struct pattern for 'Inner' must bind all 2 field(s)"
            reject_generic_method_conflict = 'conflicting inferred types'
            reject_generic_method_nongeneric = "method 'get' is not generic"
            reject_generic_method_virtual = 'generic methods cannot be virtual, abstract, or overrides'
            reject_generic_method_no_inference = 'cannot infer type arguments'
            reject_generic_method_temporary = 'struct field assignment requires a mutable local'
            reject_generic_method_wrong_type = 'expected bool, got int64'
            reject_generic_type_method_class_shadow = "method type parameter 'T' conflicts with enclosing type parameter"
            reject_generic_type_method_struct_shadow = "method type parameter 'T' conflicts with enclosing type parameter"
            reject_generic_type_method_wrong_owner_argument = "expected weak reference to 'Note', got 'Other'"
            reject_generic_type_method_virtual = 'generic methods cannot be virtual, abstract, or overrides'
            reject_generic_type_method_constraint = "type argument for 'U' must be a class"
            reject_switch_duplicate = 'duplicate switch pattern'
            reject_switch_null_exhaustiveness = "nullable enum switch expression must include 'case null'"
        }
        foreach ($name in $rejections.Keys) {
            $source = Join-Path $PSScriptRoot ($name + '.vo4')
            $result = Invoke-Captured $compiler @('--emit-c', $source, 'rejected.c')
            if ($result.Status -ne 1 -or !$result.Text.Contains($rejections[$name]) -or (Test-Path -LiteralPath rejected.c)) {
                throw "Unexpected result for ${name}: $($result.Text)"
            }
            Write-Output "PASS $name"
        }
        $badLibrary = Join-Path $PSScriptRoot 'multifile/bad_library.vo4'
        $goodFile = Join-Path $PSScriptRoot '../01_hello/main.vo4'
        $result = Invoke-Captured $compiler @('--emit-c', $goodFile, $badLibrary, 'rejected.c')
        if ($result.Status -ne 1 -or !$result.Text.Contains("${badLibrary}:2:") -or
            (Test-Path -LiteralPath rejected.c)) {
            throw "Unexpected multi-file diagnostic: $($result.Text)"
        }
        Write-Output 'PASS multi-file diagnostics identify the source file'

        $moduleRejections = @{
            generic_private = "'generic_library._copy' is private to module 'generic_library'"
            generic_method_private = "method '_private' is private"
            generic_type_method_private = "method '_private' is private"
            private_app = "'geometry._multiply' is private to module 'geometry'"
            internal_app = "'geometry.internal_number' is private to module 'geometry'"
            private_type_app = "'geometry._Hidden' is private to module 'geometry'"
            cycle_a = 'circular import'
            indirect_cycle_a = 'circular import'
            missing_app = "could not load module 'unknown_module'"
            unqualified_app = "unknown callable function 'scale'"
            private_export = "private name '_secret' cannot be public"
            alias_private = "'geometry._multiply' is private to module 'geometry'"
            select_private = "'geometry._multiply' is private to module 'geometry'"
            select_private_class = "'geometry._PrivateCounter' is private to module 'geometry'"
            select_internal = "'geometry.internal_number' is private to module 'geometry'"
            select_unknown = "module 'geometry' has no declaration 'Missing'"
            select_collision = "imported name 'rectangle' conflicts with a declaration in module 'select_collision'"
            duplicate_alias = "duplicate import binding 'geo'"
            duplicate_selection = "duplicate import binding 'Point'"
            alias_original = "module 'geometry' is not imported in this file"
            select_unlisted = "unknown callable function 'scale'"
            select_file_local = "unknown callable function 'scale'"
            select_wildcard = 'unexpected source byte 0x2a'
            select_private_overload = "'geometry.scale' is private to module 'geometry'"
        }
        foreach ($name in $moduleRejections.Keys) {
            $source = Join-Path $PSScriptRoot "modules/$name/main.vo4"
            $result = Invoke-Captured $compiler @('--emit-c', $source, 'rejected.c')
            if ($result.Status -ne 1 -or !$result.Text.Contains($moduleRejections[$name]) -or
                (Test-Path -LiteralPath rejected.c)) {
                throw "Unexpected module diagnostic for ${name}: $($result.Text)"
            }
            Write-Output "PASS module rejection $name"
        }
    } finally {
        Pop-Location
    }
} finally {
    [Console]::OutputEncoding = $previousEncoding
    # Remove only the files this script creates inside its unique temporary directory.
    foreach ($name in @('probe.c', 'program.c', 'rejected.c', 'embedded_probe.h',
        'map_probe.h', 'managed_struct_probe.h', 'collection_replacement_probe.h', 'compiler_cleanup_probe.h', 'compiler-output.c', 'compiler-diagnostics.txt') + $probeFiles) {
        $artifact = Join-Path $scratchPath $name
        if (Test-Path -LiteralPath $artifact) { Remove-Item -LiteralPath $artifact }
    }
    Remove-Item -LiteralPath $scratchPath
}
