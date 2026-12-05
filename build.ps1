[CmdletBinding()]
param(
    [string]$HellForgePath = 'E:\Hellforge\HellForge',
    [string]$ZigPath
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$sdk = Join-Path $HellForgePath 'app\sdk'
if (!$ZigPath) { $ZigPath = Join-Path $HellForgePath 'tools\zig\zig.exe' }
$launcher = Get-Content -LiteralPath (Join-Path $HellForgePath 'app\app-build.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$engine = Get-Content -LiteralPath (Join-Path $HellForgePath 'app\engine.json') -Raw -Encoding UTF8 | ConvertFrom-Json
if ($launcher.version -ne '0.5.0-beta' -or $launcher.engine -ne '0.1.58' -or
    $engine.version -ne '0.1.58' -or $engine.commit -ne '2436b974' -or $engine.build -ne '25480438') {
    throw 'Expected HellForge 0.5.0-beta, engine 0.1.58 (2436b974), game build 25480438.'
}
if ((Get-Content -LiteralPath (Join-Path $sdk 'hellforge_mod.h') -Raw -Encoding UTF8) -notmatch
    '(?m)^#define\s+HF_MOD_SDK_VERSION\s+20\b') {
    throw 'Expected HellForge SDK 20.'
}
if (!(Test-Path -LiteralPath $ZigPath -PathType Leaf)) { throw "Zig not found at $ZigPath" }

$manifestPath = Join-Path $PSScriptRoot 'hellforge-mod.json'
$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
if ($manifest.format -ne 1 -or $manifest.id -cne 'local.seaf-artillery-custom' -or
    $manifest.version -cne '1.0.0' -or $manifest.gameplay -ne $false -or $manifest.coop -cne 'per-player' -or
    $manifest.code.sdk -ne 20 -or $manifest.code.game -cne '25480438' -or !$manifest.code.prebuilt -or
    $manifest.code.dll -cne 'seaf_artillery_custom.dll') {
    throw 'Unexpected SEAF Artillery Custom manifest identity or compatibility fields.'
}

$output = [IO.Directory]::CreateDirectory((Join-Path $PSScriptRoot 'build')).FullName
if ([IO.File]::GetAttributes($output) -band [IO.FileAttributes]::ReparsePoint) {
    throw "Build directory is a reparse point: $output"
}
$stage = [IO.Directory]::CreateDirectory((Join-Path $output ('.stage-' + [guid]::NewGuid().ToString('N')))).FullName
$oldGlobalCache = $env:ZIG_GLOBAL_CACHE_DIR
$oldLocalCache = $env:ZIG_LOCAL_CACHE_DIR
try {
    $env:ZIG_GLOBAL_CACHE_DIR = Join-Path $stage 'zig-global'
    $env:ZIG_LOCAL_CACHE_DIR = Join-Path $stage 'zig-local'
    $dll = Join-Path $stage $manifest.code.dll
    $sourceFiles = @('src/seaf_artillery_custom.c', 'src/seaf_plan.c', 'src/always_artillery.c',
        'src/seaf_plan.h', 'src/always_artillery.h')
    $entryFiles = @('hellforge-mod.json', 'SeafArtilleryCustom.ini', 'README.md') + $sourceFiles
    $compile = @('cc', '-target', 'x86_64-windows-gnu', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter', '-shared', '-I', $sdk, (Join-Path $PSScriptRoot $sourceFiles[0]),
        (Join-Path $PSScriptRoot $sourceFiles[1]), (Join-Path $PSScriptRoot $sourceFiles[2]), '-o', $dll)
    & $ZigPath @compile
    if ($LASTEXITCODE -ne 0) { throw "Zig failed with exit code $LASTEXITCODE" }
    if ((Get-Item -LiteralPath $dll).Length -eq 0) { throw "Zig produced an empty DLL at $dll" }

    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $zipName = "SeafArtilleryCustom-$($manifest.version).zip"
    $stagedZip = Join-Path $stage $zipName
    $archive = [IO.Compression.ZipFile]::Open($stagedZip, [IO.Compression.ZipArchiveMode]::Create)
    try {
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $dll, $manifest.code.dll)
        foreach ($name in $entryFiles) {
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, (Join-Path $PSScriptRoot $name), $name)
        }
    } finally {
        $archive.Dispose()
    }
    $result = Join-Path $output $zipName
    if (Test-Path -LiteralPath $result) {
        if ([IO.File]::GetAttributes($result) -band ([IO.FileAttributes]::Directory -bor [IO.FileAttributes]::ReparsePoint)) {
            throw "Build destination is not a regular file: $result"
        }
    }
    Move-Item -LiteralPath $stagedZip -Destination $result -Force
    Write-Output $result
} finally {
    $env:ZIG_GLOBAL_CACHE_DIR = $oldGlobalCache
    $env:ZIG_LOCAL_CACHE_DIR = $oldLocalCache
    $resolved = (Resolve-Path -LiteralPath $stage).ProviderPath
    if ($resolved -ne $stage -or [IO.Path]::GetDirectoryName($resolved) -ne $output -or
        ([IO.File]::GetAttributes($resolved) -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Unexpected staging path $resolved"
    }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
