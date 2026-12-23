# Compile the recompiled image and runtime into a static library for arm64-v8a.
param(
    [string]$Ndk = "$env:ANDROID_HOME/ndk/28.2.13676358",
    [string]$Src = 'build/recomp/src',
    [string]$Obj = 'build/recomp/obj',
    [string]$Lib = 'build/recomp/librecomp.a',
    [int]$Jobs = [Math]::Max(1, [Environment]::ProcessorCount - 1),
    [ValidateSet('-O0', '-O1', '-O2', '-O3', '-Os', '-Oz')]
    [string]$Opt = '-O2',
    [string]$GameDir = '../Program Files/Eidos/Total Overdose',
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$clang = Join-Path $Ndk 'toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe'
$ar    = Join-Path $Ndk 'toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-ar.exe'
foreach ($tool in @($clang, $ar)) {
    if (-not (Test-Path $tool)) { throw "missing toolchain component: $tool" }
}

New-Item -ItemType Directory -Force -Path $Obj | Out-Null

& python -I (Join-Path $PSScriptRoot 'gen_tables.py') --game-dir $GameDir
if ($LASTEXITCODE -ne 0) { throw 'could not generate the merged tables' }
$moduleSources = Get-ChildItem -Path (Join-Path (Split-Path $Src -Parent) 'modules/*/src/*.c') |
    ForEach-Object { $_.FullName }

# One argument per line keeps paths with spaces intact.
function Write-ResponseFile([string]$name, [string[]]$arguments) {
    $path = Join-Path $Obj "$name.rsp"
    Set-Content -LiteralPath $path -Value $arguments -Encoding utf8NoBOM
    return "@$path"
}

# Use -O2 for shipped lifted code; -O1 remains available for iteration.
$flags = @(
    '--target=aarch64-linux-android24'
    $Opt
    '-ffp-contract=off'      # match x86 non-FMA float rounding
    '-fno-strict-aliasing'   # the guest aliases its own memory freely
    '-fwrapv'                # guest arithmetic is defined to wrap
    '-Wno-unused-label'      # one label per guest instruction, most unused
    '-Wno-unused-variable'
    '-Wno-unused-but-set-variable'
    '-ffunction-sections'
    '-fdata-sections'
    "-I$Src"
    '-Irecomp/runtime'
)

$sources = @()
$sources += Get-ChildItem -Path $Src -Filter '*.c' | ForEach-Object { $_.FullName }
$sources += $moduleSources
$duplicates = $sources | Group-Object { [IO.Path]::GetFileNameWithoutExtension($_) } | Where-Object Count -gt 1
if ($duplicates) { throw "object name collision: $($duplicates.Name -join ', ')" }

# The runtime itself is compiled by the app's CMake build, not here.
# Skip translation units whose object is newer than the source and the headers
# it depends on; most of the time goes into a few very large shards.
# Runtime units depend on every runtime header. Generated shards depend on the
# headers that shape their code (recomp_runtime.h, x86_state.h); the generated
# prototype list is excluded because it changes on every lift and a shard that
# references a new function has itself changed.
function Get-NewestStamp($items) {
    ($items | Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1).LastWriteTimeUtc
}
$runtimeDir = (Resolve-Path 'recomp/runtime').Path
$runtimeHeaders = Get-ChildItem -Path $runtimeDir -Filter '*.h'
$runtimeHeaderStamp = Get-NewestStamp $runtimeHeaders
$shardHeaderStamp = Get-NewestStamp ($runtimeHeaders | Where-Object { $_.Name -in @('recomp_runtime.h', 'x86_state.h', 'tod_hud.h') })
$flagsPath = Join-Path $Obj 'compile-flags.txt'
$flagsKey = (@((Resolve-Path $clang).Path, (Get-Item $clang).LastWriteTimeUtc.Ticks) + $flags) -join "`n"
$sameFlags = (Test-Path -LiteralPath $flagsPath) -and
    ([IO.File]::ReadAllText((Resolve-Path $flagsPath).Path) -ceq $flagsKey)
if (-not $sameFlags) {
    Write-Host "compiler/flags changed; rebuilding with $Opt"
    if (Test-Path -LiteralPath $flagsPath) { Remove-Item -LiteralPath $flagsPath }
}
$pending = @()
$objects = @()
$skipped = 0
foreach ($source in $sources) {
    $object = Join-Path $Obj ([IO.Path]::GetFileNameWithoutExtension($source) + '.o')
    $objects += '"' + $object.Replace('\', '/') + '"'
    $sourceItem = Get-Item $source
    $stamp = $sourceItem.LastWriteTimeUtc
    $headerStamp = if ($sourceItem.DirectoryName -eq $runtimeDir) { $runtimeHeaderStamp } else { $shardHeaderStamp }
    if ($headerStamp -gt $stamp) { $stamp = $headerStamp }
    if (-not $Force -and $sameFlags -and (Test-Path $object) -and
        (Get-Item $object).LastWriteTimeUtc -gt $stamp) {
        $skipped++
        continue
    }
    $pending += $source
}
if ($skipped) { Write-Host "up to date: $skipped" }

Write-Host "compiling $($pending.Count) translation units with $Jobs jobs"
$sw = [Diagnostics.Stopwatch]::StartNew()

$results = $pending | Sort-Object { (Get-Item $_).Length } -Descending | ForEach-Object -ThrottleLimit $Jobs -Parallel {
    $source = $_
    $name = [IO.Path]::GetFileNameWithoutExtension($source)
    $object = Join-Path $using:Obj "$name.o"
    $output = & $using:clang @($using:flags) -c $source -o $object 2>&1
    [pscustomobject]@{
        Name   = $name
        Object = $object
        Code   = $LASTEXITCODE
        Output = ($output | Out-String)
    }
}

$sw.Stop()
$failed = $results | Where-Object Code -ne 0
foreach ($failure in $failed) {
    Write-Host "FAILED $($failure.Name)" -ForegroundColor Red
    Write-Host $failure.Output
}
Write-Host ("compiled {0}/{1} in {2:N1} s" -f (@($results).Count - @($failed).Count), @($results).Count, $sw.Elapsed.TotalSeconds)
if ($failed) { throw "$(@($failed).Count) translation units failed" }
[IO.File]::WriteAllText([IO.Path]::GetFullPath($flagsPath), $flagsKey)

$archiveRsp = Write-ResponseFile 'archive' $objects
$pendingArchive = "$Lib.pending"
if (Test-Path $pendingArchive) { Remove-Item -LiteralPath $pendingArchive }
& $ar rcs $pendingArchive $archiveRsp
if ($LASTEXITCODE -ne 0) { throw 'could not create the ARM64 archive' }
Move-Item -Force -LiteralPath $pendingArchive -Destination $Lib
Write-Host ("archive: {0}  ({1:N1} MB)" -f $Lib, ((Get-Item $Lib).Length / 1MB))
