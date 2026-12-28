# Run from an x64 MSVC developer shell with CMake and Ninja on PATH.
# Inputs are extracted Protobuf 37.1, Abseil 20250814.1 and optional zlib 1.4.
# Uses local sources only. The protocol compiler is supplied separately.
param(
    [string]$Protobuf = '.deps/protobuf-37.1-src/protobuf-37.1',
    [string]$Abseil = '.deps/abseil-cpp',
    [string]$Zlib = '.deps/zlib-src/zlib-1.4',
    [string]$Schema
)

$ErrorActionPreference = 'Stop'
function Invoke-DebuggerCMake {
    & cmake.exe @args
    if ($LASTEXITCODE) { throw "CMake failed ($LASTEXITCODE)" }
}

if ($Schema) { $Schema = (Resolve-Path -LiteralPath $Schema).Path }
Push-Location (Split-Path -Parent $PSScriptRoot)
try {
    $abslPath = (Resolve-Path -LiteralPath $Abseil).Path.Replace('\', '/')
    $prefix = (Join-Path $PWD '.deps/protobuf-install').Replace('\', '/')
    $build = '.deps/lite-msvc'
    Invoke-DebuggerCMake -S $Protobuf -B $build -G 'Ninja Multi-Config' `
        "-DCMAKE_INSTALL_PREFIX=$prefix" -DCMAKE_CXX_STANDARD=20 -DCMAKE_DEBUG_POSTFIX=d `
        -Dprotobuf_MSVC_STATIC_RUNTIME=OFF -Dprotobuf_BUILD_PROTOC_BINARIES=OFF `
        -Dprotobuf_BUILD_LIBPROTOBUF=OFF -Dprotobuf_BUILD_LIBUPB=OFF -Dprotobuf_WITH_ZLIB=OFF `
        -Dprotobuf_FORCE_FETCH_DEPENDENCIES=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON `
        "-DFETCHCONTENT_SOURCE_DIR_ABSL=$abslPath" -DABSL_PROPAGATE_CXX_STD=ON
    foreach ($config in 'Debug', 'Release') {
        Invoke-DebuggerCMake --build $build --config $config --parallel 8
        Invoke-DebuggerCMake --install $build --config $config
    }
    if (Test-Path -LiteralPath $Zlib) {
        Invoke-DebuggerCMake -S $Zlib -B .deps/zlib-debug -G Ninja -DCMAKE_BUILD_TYPE=Debug `
            -DZLIB_BUILD_TESTING=OFF -DZLIB_BUILD_SHARED=OFF -DZLIB_INSTALL=OFF
        Invoke-DebuggerCMake --build .deps/zlib-debug --target zlibstatic
    }
    if ($Schema) {
        if ((& protoc.exe --version) -ne 'libprotoc 37.1') { throw 'Expected protoc 37.1' }
        New-Item -ItemType Directory -Path generated -Force | Out-Null
        & protoc.exe "--proto_path=$(Split-Path -Parent $Schema)" --cpp_out=generated $Schema
        if ($LASTEXITCODE) { throw 'Debugger protocol generation failed' }
    }
}
finally {
    Pop-Location
}
