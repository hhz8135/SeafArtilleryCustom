[CmdletBinding()]
param(
    [string]$ZipPath = (Join-Path $PSScriptRoot '..\build\SeafArtilleryCustom-1.0.0.zip'),
    [string]$ZigPath = 'E:\Hellforge\HellForge\tools\zig\zig.exe',
    [string]$PythonPath = 'python',
    [string]$HellForgePath = 'E:\Hellforge\HellForge'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$zip = (Resolve-Path -LiteralPath $ZipPath).ProviderPath
$checkCrc = @'
import sys
import zipfile

with zipfile.ZipFile(sys.argv[1]) as archive:
    invalid = archive.testzip()
    if invalid is not None:
        raise SystemExit('Invalid ZIP member CRC: ' + invalid)
'@
& $PythonPath -c $checkCrc $zip
if ($LASTEXITCODE -ne 0) { throw "ZIP CRC check failed with exit code $LASTEXITCODE" }

$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).ProviderPath
$temp = (Resolve-Path -LiteralPath ([IO.Path]::GetTempPath())).ProviderPath
$stage = [IO.Directory]::CreateDirectory((Join-Path $temp ('seaf-verify-' + [guid]::NewGuid().ToString('N')))).FullName
$oldGlobalCache = $env:ZIG_GLOBAL_CACHE_DIR
$oldLocalCache = $env:ZIG_LOCAL_CACHE_DIR
try {
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $dll = 'seaf_artillery_custom.dll'
    $expected = @($dll, 'hellforge-mod.json', 'SeafArtilleryCustom.ini', 'README.md',
        'src/seaf_artillery_custom.c', 'src/seaf_plan.c', 'src/always_artillery.c',
        'src/seaf_plan.h', 'src/always_artillery.h')
    $archive = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
        if ($archive.Entries.Count -ne $expected.Count) { throw 'Unexpected ZIP member count.' }
        foreach ($name in $expected) {
            $entry = $archive.GetEntry($name)
            if (!$entry -or $entry.Length -le 0) { throw "Missing or empty ZIP member $name" }
            $destination = Join-Path $stage $name
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination))
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $destination)
            if ((Get-Item -LiteralPath $destination).Length -ne $entry.Length) {
                throw "Truncated ZIP member $name"
            }
            if ($name -ne $dll -and (Get-FileHash -LiteralPath $destination).Hash -ne
                (Get-FileHash -LiteralPath (Join-Path $root $name)).Hash) {
                throw "ZIP member $name differs from the project file"
            }
        }
    } finally {
        $archive.Dispose()
    }

    $manifest = Get-Content -LiteralPath (Join-Path $stage 'hellforge-mod.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($manifest.format -ne 1 -or $manifest.id -cne 'local.seaf-artillery-custom' -or
        $manifest.version -cne '1.0.0' -or $manifest.gameplay -ne $false -or $manifest.coop -cne 'per-player' -or
        $manifest.code.sdk -ne 20 -or $manifest.code.game -cne '25480438' -or !$manifest.code.prebuilt -or
        $manifest.code.dll -cne $dll) {
        throw 'Unexpected manifest identity or compatibility fields in final ZIP.'
    }
    $pe = [IO.File]::ReadAllBytes((Join-Path $stage $dll))
    if ($pe.Length -lt 88 -or [BitConverter]::ToUInt16($pe, 0) -ne 0x5A4D) { throw 'DLL has no MZ header.' }
    $header = [BitConverter]::ToInt32($pe, 0x3C)
    if ($header -lt 0x40 -or $header -gt $pe.Length - 26 -or
        [BitConverter]::ToUInt32($pe, $header) -ne 0x4550 -or
        [BitConverter]::ToUInt16($pe, $header + 4) -ne 0x8664 -or
        !([BitConverter]::ToUInt16($pe, $header + 22) -band 0x2000) -or
        [BitConverter]::ToUInt16($pe, $header + 24) -ne 0x20B) {
        throw 'ZIP member is not an x86-64 PE32+ DLL.'
    }

    $env:ZIG_GLOBAL_CACHE_DIR = Join-Path $stage 'zig-global'
    $env:ZIG_LOCAL_CACHE_DIR = Join-Path $stage 'zig-local'
    $source = Join-Path $stage 'src'
    $test = Join-Path $stage 'plan_test.exe'
    $compile = @('cc', '-target', 'x86_64-windows-gnu', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
        '-I', $source, (Join-Path $source 'seaf_plan.c'), (Join-Path $PSScriptRoot 'plan_test.c'), '-o', $test)
    & $ZigPath @compile
    if ($LASTEXITCODE -ne 0) { throw "Building offline tests failed with exit code $LASTEXITCODE" }
    Push-Location -LiteralPath $stage
    try {
        & $test 'SeafArtilleryCustom.ini'
        if ($LASTEXITCODE -ne 0) { throw "Offline tests failed with exit code $LASTEXITCODE" }
    } finally {
        Pop-Location
    }

    $sdk = Join-Path $HellForgePath 'app\sdk'
    $spawnTest = Join-Path $stage 'spawn_test.exe'
    $compile = @('cc', '-target', 'x86_64-windows-gnu', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter', '-I', $sdk, '-I', $source, (Join-Path $source 'seaf_plan.c'),
        (Join-Path $source 'always_artillery.c'), (Join-Path $PSScriptRoot 'spawn_test.c'), '-o', $spawnTest)
    & $ZigPath @compile
    if ($LASTEXITCODE -ne 0) { throw "Building native spawn tests failed with exit code $LASTEXITCODE" }
    & $spawnTest
    if ($LASTEXITCODE -ne 0) { throw "Native spawn tests failed with exit code $LASTEXITCODE" }
    Write-Output "Verified final ZIP $zip"
} finally {
    $env:ZIG_GLOBAL_CACHE_DIR = $oldGlobalCache
    $env:ZIG_LOCAL_CACHE_DIR = $oldLocalCache
    $resolved = (Resolve-Path -LiteralPath $stage).ProviderPath
    if ($resolved -ne $stage -or
        [IO.Path]::GetDirectoryName($resolved).TrimEnd([char]'\') -ne $temp.TrimEnd([char]'\') -or
        ([IO.File]::GetAttributes($resolved) -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Unexpected verification path $resolved"
    }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
