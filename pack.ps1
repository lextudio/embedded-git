#!/usr/bin/env pwsh
# Makes the package from artifacts/native, which must have every platform: pack.ps1 [-Tag v0.1.0] [-Allow <platforms that may lack>]
param([string]$Tag, [string[]]$Allow = @())

$ErrorActionPreference = 'Stop'
$Allow = @($Allow.ForEach({ $_.Split(',') }))  # `pwsh pack.ps1` gives one text.
$project = "$PSScriptRoot/src/LeXtudio.EmbeddedGit/LeXtudio.EmbeddedGit.csproj"
$dotnet = $env:DOTNET ? $env:DOTNET : 'dotnet'
$version = ([xml][IO.File]::ReadAllText($project)).SelectSingleNode('//Version').InnerText
if ($Tag -and $Tag -cne "v$version") { throw "The tag $Tag is not that of version $version." }

$output = "$PSScriptRoot/artifacts/packages"
if ([IO.Directory]::Exists($output)) { [IO.Directory]::Delete($output, $true) }
& $dotnet pack $project -c Release -o $output --nologo -v:q
if ($LASTEXITCODE -ne 0) { throw 'Not packed.' }

$expected = @{
    'win-x64' = 'runtimes/win-x64/native/embedded-git.dll'
    'win-arm64' = 'runtimes/win-arm64/native/embedded-git.dll'
    'linux-x64' = 'runtimes/linux-x64/native/libembedded-git.so'
    'linux-arm64' = 'runtimes/linux-arm64/native/libembedded-git.so'
    'osx-arm64' = 'runtimes/osx-arm64/native/libembedded-git.dylib'
    'android-arm64' = 'runtimes/android-arm64/native/libembedded-git.so'
    'android-x64' = 'runtimes/android-x64/native/libembedded-git.so'
    'ios-arm64' = 'buildTransitive/ios-arm64/libembedded-git.a'
    'browser-wasm' = 'browser/program.wasm'
}
$wanted = @($expected.Keys.Where({ $_ -cnotin $Allow }).ForEach({ $expected[$_] })) + 'browser/program.js', 'THIRD-PARTY-NOTICES/libgit2/COPYING', 'buildTransitive/LeXtudio.EmbeddedGit.targets'
$package = "$output/LeXtudio.EmbeddedGit.$version.nupkg"
$archive = [IO.Compression.ZipFile]::OpenRead($package)
try { $missing = $wanted.Where({ $_ -cnotin $archive.Entries.FullName }) } finally { $archive.Dispose() }
if ($missing) { throw "The package lacks $($missing -join ', ')." }
"$package`: $([Math]::Round([IO.FileInfo]::new($package).Length / 1MB, 1)) MB"
