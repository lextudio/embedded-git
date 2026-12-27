#!/usr/bin/env pwsh
# Compiles `git` for one platform: libgit2 (native/libgit2, unchanged) and the program in native/git.
#
#   build.ps1 <platform>            # into artifacts/native/<platform>
#
# browser-wasm   program.js and program.wasm, with the C compiler of .NET's workload wasm-tools (DOTNET is the program, if it is not `dotnet`)
# ios-arm64      libembedded-git.a, with Xcode
# osx-arm64      libembedded-git.dylib, with Xcode
# android-*      libembedded-git.so, with the NDK in ANDROID_NDK_HOME
# linux-*        libembedded-git.so, with clang, or the compiler CC, on a machine of that kind
# win-*          embedded-git.dll, with llvm-mingw, whose folder is LLVM_MINGW
param([Parameter(Mandatory)][ValidateSet('browser-wasm', 'ios-arm64', 'osx-arm64', 'android-arm64', 'android-x64', 'linux-x64', 'linux-arm64', 'win-x64', 'win-arm64')][string]$Platform)

$ErrorActionPreference = 'Stop'
$source = "$PSScriptRoot/native/libgit2"
$own = "$PSScriptRoot/native/git"
$objects = "$PSScriptRoot/artifacts/objects/$Platform"
$output = "$PSScriptRoot/artifacts/native/$Platform"
if (-not [IO.File]::Exists("$source/COPYING")) { throw 'native/libgit2 is empty: git submodule update --init' }

function Get-Text([string]$program, [string[]]$arguments) {
    $text = & $program @arguments
    if ($LASTEXITCODE -ne 0) { throw "Failed: $program $arguments" }
    return "$text".Trim()
}

<# The compiler lies in packs of the .NET SDK, and finds its parts through these variables. #>
function Find-Emscripten {
    $dotnet = $env:DOTNET ? $env:DOTNET : 'dotnet'
    $version = Get-Text $dotnet --version
    $line = @(& $dotnet --list-sdks).Where({ $_.StartsWith("$version [", 'Ordinal') }, 'First')
    if (-not $line) { throw "$dotnet does not list its SDK $version" }
    $packs = [IO.Path]::GetFullPath("$($line[0].Substring($version.Length + 2).TrimEnd(']'))/../packs")
    $sdk = [IO.Directory]::GetDirectories($packs, 'Microsoft.NET.Runtime.Emscripten.*.Sdk.*') |
        Sort-Object { [version]([IO.Path]::GetFileName($_) -creplace '^Microsoft\.NET\.Runtime\.Emscripten\.([\d.]+)\.Sdk\..*', '$1') } | Select-Object -Last 1
    if (-not $sdk) { throw "$packs has no C compiler: dotnet workload install wasm-tools" }
    $find = {
        param([string]$part)
        $pack = [IO.Path]::GetDirectoryName($sdk) + '/' + [IO.Path]::GetFileName($sdk).Replace('.Sdk.', ".$part.")
        if (-not [IO.Directory]::Exists($pack)) { return $null }  # Linux uses its own Python.
        $newest = [IO.Directory]::GetDirectories($pack) | Sort-Object { [IO.Directory]::GetLastWriteTimeUtc($_) } | Select-Object -Last 1
        return "$newest/tools"
    }
    $program = $IsWindows ? '.exe' : ''
    $tools = & $find Sdk
    $env:DOTNET_EMSCRIPTEN_LLVM_ROOT = "$tools/bin"
    $env:DOTNET_EMSCRIPTEN_BINARYEN_ROOT = $tools
    $env:DOTNET_EMSCRIPTEN_NODE_JS = "$(& $find Node)/bin/node$program"
    $env:EM_CONFIG = "$tools/emscripten/.emscripten"
    $env:EM_CACHE = "$(& $find Cache)/emscripten/cache"
    $env:EM_FROZEN_CACHE = '1'
    $env:PYTHONUTF8 = '1'
    $env:EM_WORKAROUND_PYTHON_BUG_34780 = '1'
    if ($python = & $find Python) {
        $env:EMSDK_PYTHON = $IsWindows ? "$python/python.exe" : "$python/bin/python3"
        $env:PATH = [IO.Path]::GetDirectoryName($env:EMSDK_PYTHON) + [IO.Path]::PathSeparator + $env:PATH
    }
    return "$tools/emscripten/emcc" + ($IsWindows ? '.bat' : '')
}

# How to compile, and how to link all objects. Only embedded_git_run is visible: an application may have a zlib of its own.
$system, $architecture = $Platform.Split('-')
$options = @('-Os', '-ffunction-sections', '-fdata-sections', '-fvisibility=hidden')
$library = 'libembedded-git.so'
$link = @('-shared', '-Wl,--gc-sections', "-Wl,--version-script=$own/exports.map", '-Wl,-z,max-page-size=16384', '-Wl,-soname,libembedded-git.so', '-Wl,-s')
switch ($system) {
    'browser' {
        $compiler = Find-Emscripten
        $options = @('-Os', '-fwasm-exceptions', '-msimd128', '-sSUPPORT_LONGJMP=wasm')
        $library = 'program.js'
        $link = @('-sMODULARIZE', '-sEXPORT_ES6', '-sENVIRONMENT=worker,node', '-sALLOW_MEMORY_GROWTH', '-sMAXIMUM_MEMORY=4GB', '-sINITIAL_MEMORY=32MB', '-sSTACK_SIZE=2MB',
            '-sINVOKE_RUN=0', '-sFORCE_FILESYSTEM', '-sEXPORTED_RUNTIME_METHODS=FS,HEAPU8,callMain')
    }
    'ios' {
        $compiler = Get-Text xcrun '--sdk', 'iphoneos', '--find', 'clang'
        $options += '-target', 'arm64-apple-ios15.0', '-isysroot', (Get-Text xcrun '--sdk', 'iphoneos', '--show-sdk-path')
        $library = 'libembedded-git.a'
    }
    'osx' {
        $compiler = Get-Text xcrun '--find', 'clang'
        $options += '-target', 'arm64-apple-macos13.0', '-isysroot', (Get-Text xcrun '--show-sdk-path')
        $library = 'libembedded-git.dylib'
        $link = @('-dynamiclib', '-Wl,-dead_strip', '-Wl,-x', '-Wl,-exported_symbol,_embedded_git_run', '-install_name', '@rpath/libembedded-git.dylib')
    }
    'android' {
        if (-not $env:ANDROID_NDK_HOME) { throw 'ANDROID_NDK_HOME is not set' }
        $compiler = [IO.Directory]::GetDirectories("$env:ANDROID_NDK_HOME/toolchains/llvm/prebuilt")[0] + '/bin/clang'
        $options += '-target', (($architecture -ceq 'x64' ? 'x86_64' : 'aarch64') + '-linux-android26'), '-fPIC'
    }
    'linux' {
        $compiler = $env:CC ? $env:CC : 'clang'
        $options += '-fPIC'
    }
    'win' {
        if (-not $env:LLVM_MINGW) { throw 'LLVM_MINGW is not set' }
        $compiler = "$env:LLVM_MINGW/bin/clang" + ($IsWindows ? '.exe' : '')
        $options += '-target', (($architecture -ceq 'x64' ? 'x86_64' : 'aarch64') + '-w64-mingw32'), '-DWIN32', '-D_WIN32_WINNT=0x0A00', '-D__USE_MINGW_ANSI_STDIO=1', '-D_POSIX_THREAD_SAFE_FUNCTIONS'
        $library = 'embedded-git.dll'
        $link = @('-shared', '-Wl,--gc-sections', '-Wl,-s', '-static', '-lws2_32', '-lsecur32', '-ladvapi32', '-lole32', '-lrpcrt4', '-lcrypt32', '-lwinpthread')
    }
}
$options += '-D_GNU_SOURCE', '-Wno-incompatible-pointer-types', '-DPCRE2_STATIC', '-DPCRE2_EXPORT=', '-DPCRE2_EXP_DECL=extern', '-DPCRE2_EXP_DEFN='
# libgit2 has a process.h of its own, which the system's headers must not get for <process.h>.
$includes = @("-I$own", "-I$source/include", '-iquote', "$source/src/util", '-iquote', "$source/src/libgit2") + @('pcre2', 'zlib', 'xdiff', 'llhttp').ForEach({ "-I$source/deps/$_" })
$systemFiles = $system -ceq 'win' ? 'win32' : 'unix'
# The switches are those of libgit2's CMake files.
$groups = @(
    @{ Files = "$source/src/libgit2/*.c", "$source/src/libgit2/streams/*.c", "$source/src/libgit2/transports/*.c", "$source/src/util/*.c", "$source/src/util/allocators/*.c", "$source/src/util/$systemFiles/*.c"
       Options = '-DPCRE2_CODE_UNIT_WIDTH=8' }
    @{ Files = "$source/src/util/hash/builtin.c", "$source/src/util/hash/collisiondetect.c", "$source/src/util/hash/rfc6234/*.c", "$source/src/util/hash/sha1dc/*.c"
       Options = '-DSHA1DC_NO_STANDARD_INCLUDES=1', '-DSHA1DC_CUSTOM_INCLUDE_SHA1_C="git2_util.h"', '-DSHA1DC_CUSTOM_INCLUDE_UBC_CHECK_C="git2_util.h"' }
    @{ Files = "$source/deps/xdiff/*.c", "$source/deps/llhttp/*.c"; Options = @() }
    @{ Files = "$source/deps/zlib/*.c"; Options = @('-DNO_VIZ', '-DSTDC', '-DNO_GZIP') + ($system -ceq 'win' ? @() : @('-DHAVE_SYS_TYPES_H', '-DHAVE_STDINT_H', '-DHAVE_STDDEF_H', '-DHAVE_UNISTD_H')) }
    @{ Files = "$source/deps/pcre2/*.c"
       Options = '-DPCRE2_CODE_UNIT_WIDTH=8', '-DSUPPORT_PCRE2_8', '-DSUPPORT_UNICODE', '-DNEWLINE_DEFAULT=2', '-DLINK_SIZE=2', '-DMAX_VARLOOKBEHIND=255', '-DPARENS_NEST_LIMIT=250',
           '-DHEAP_LIMIT=20000000', '-DMATCH_LIMIT=10000000', '-DMATCH_LIMIT_DEPTH=MATCH_LIMIT', '-DMAX_NAME_SIZE=128', '-DMAX_NAME_COUNT=10000' }
    @{ Files = "$own/*.c"; Options = '-Wall', '-Werror', '-Wincompatible-pointer-types'; IsOwn = $true }
)
foreach ($folder in $objects, $output) {
    if ([IO.Directory]::Exists($folder)) { [IO.Directory]::Delete($folder, $true) }
    [void][IO.Directory]::CreateDirectory($folder)
}
$work = foreach ($group in $groups) {
    foreach ($file in (Get-ChildItem $group.Files).Where({ $_.Name -cne 'pcre2_fuzzsupport.c' })) {
        @{ File = $file.FullName; Options = $group.IsOwn ? $group.Options : @($group.Options) + '-w'
           Object = "$objects/" + $file.FullName.Substring($PSScriptRoot.Length + 1).Replace('\', '/').Replace('/', '-') + '.o' }
    }
}
"> $($work.Count) files for $Platform"
$failed = @($work | ForEach-Object -ThrottleLimit ([Math]::Max(2, [Environment]::ProcessorCount / 2)) -Parallel {
    $options, $includes = $using:options, $using:includes
    $says = & $using:compiler -c $_.File -o $_.Object @options @($_.Options) @includes 2>&1
    if ($LASTEXITCODE -ne 0) { "$($_.File)`n$($says -join "`n")" }
})
if ($failed) {
    $failed | Out-Host
    throw "$($failed.Count) files did not compile"
}

$list = "$objects/objects.txt"
[IO.File]::WriteAllLines($list, [string[]]$work.ForEach({ '"' + $_.Object.Replace('\', '/') + '"' }))
if ($system -ceq 'ios') {
    # One object in which everything else is private, and an archive of it.
    & $compiler @options -nostdlib -r "@$list" '-Wl,-exported_symbol,_embedded_git_run' -o "$objects/all.o"
    if ($LASTEXITCODE -eq 0) { & xcrun libtool -static -o "$output/$library" "$objects/all.o" }
}
else { & $compiler @options "@$list" -o "$output/$library" @link }
if ($LASTEXITCODE -ne 0) { throw 'git was not linked.' }
foreach ($file in [IO.Directory]::GetFiles($output)) { '{0}: {1:0} KB' -f [IO.Path]::GetFileName($file), ([IO.FileInfo]::new($file).Length / 1KB) }
