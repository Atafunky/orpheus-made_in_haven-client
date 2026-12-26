# Build helper for this repository.
#
# clang-cl needs the MSVC/SDK environment (INCLUDE/LIB), so this script loads
# vcvars64.bat and then drives CMake + Ninja. It also uses the CMake/Ninja that
# ship with Visual Studio, so nothing has to be on PATH.
#
# Examples:
#   pwsh -File scripts/build.ps1 -Configure -Build -Test
#   pwsh -File scripts/build.ps1 -Build -Target hooks_test
#   pwsh -File scripts/build.ps1 -Build -Target hooks -Config Release

param(
    [string]$VSInstall = 'D:\Program\VisualStudio',
    [string]$ClangRoot = 'D:\Program\llvm\clang+llvm-19.1.6-x86_64-pc-windows-msvc',
    [string]$BuildDir = 'build',
    [string]$Config = 'Debug',
    [string]$Target = '',
    [switch]$Configure,
    [switch]$Build = $true,
    [switch]$Test
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$cmake = Join-Path $VSInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$ctest = Join-Path $VSInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
$ninja = Join-Path $VSInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
$vcvars = Join-Path $VSInstall 'VC\Auxiliary\Build\vcvars64.bat'
$clangCl = Join-Path $ClangRoot 'bin\clang-cl.exe'

foreach ($tool in @($cmake, $ninja, $vcvars, $clangCl)) {
    if (-not (Test-Path $tool)) {
        throw "Required tool not found: $tool"
    }
}

Write-Host "Loading MSVC environment from $vcvars"
$environment = & cmd.exe /c "`"$vcvars`" >nul 2>&1 && set"
foreach ($line in $environment) {
    if ($line -match '^([^=]+)=(.*)$') {
        Set-Item -Path "env:$($matches[1])" -Value $matches[2]
    }
}

Push-Location $repoRoot
try {
    $cache = Join-Path $BuildDir 'CMakeCache.txt'
    if ($Configure -or -not (Test-Path $cache)) {
        Write-Host "Configuring $BuildDir ($Config)"
        # CMake writes these paths into .cmake files, where backslashes are
        # escape characters. Forward slashes work everywhere on Windows.
        $clangClArg = $clangCl.Replace('\', '/')
        $ninjaArg = $ninja.Replace('\', '/')
        & $cmake -S . -B $BuildDir -G Ninja `
            "-DCMAKE_BUILD_TYPE=$Config" `
            "-DCMAKE_MAKE_PROGRAM=$ninjaArg" `
            "-DCMAKE_CXX_COMPILER=$clangClArg"
        if ($LASTEXITCODE -ne 0) { throw "CMake configure failed with exit code $LASTEXITCODE" }
    }

    if ($Build) {
        $arguments = @('-C', $BuildDir)
        if ($Target) { $arguments += $Target }
        Write-Host "Building: ninja $($arguments -join ' ')"
        & $ninja @arguments
        if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
    }

    if ($Test) {
        Write-Host "Running tests"
        & $ctest --test-dir $BuildDir -C $Config --output-on-failure
        if ($LASTEXITCODE -ne 0) { throw "Tests failed with exit code $LASTEXITCODE" }
    }
}
finally {
    Pop-Location
}
