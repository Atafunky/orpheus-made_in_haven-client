# Run from an x64 developer shell, or supply a Visual Studio install directory.
param(
    [string]$VSInstall = $env:VSINSTALLDIR,
    [string]$BuildDir = 'build',
    [ValidateSet('Debug', 'Release')][string]$Config = 'Release',
    [string]$Target = '',
    [string]$ProtobufPrefix = '',
    [string]$ReleaseDir = '',
    [string]$DeployDir = '',
    [switch]$Configure,
    [switch]$Test
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $VSInstall) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $VSInstall = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    }
}

$cmake = 'cmake.exe'
$ctest = 'ctest.exe'
$ninja = ''
if ($VSInstall) {
    $vcvars = Join-Path $VSInstall 'VC/Auxiliary/Build/vcvars64.bat'
    $quote = [char]34
    $environment = & cmd.exe /c "$quote$vcvars$quote >nul && set"
    if ($LASTEXITCODE -ne 0) { throw 'Could not load the MSVC environment' }
    foreach ($line in $environment) {
        if ($line -match '^([^=]+)=(.*)$') {
            Set-Item -Path "env:$($matches[1])" -Value $matches[2]
        }
    }
    $tools = Join-Path $VSInstall 'Common7/IDE/CommonExtensions/Microsoft/CMake'
    $vsCmake = Join-Path $tools 'CMake/bin/cmake.exe'
    $vsNinja = Join-Path $tools 'Ninja/ninja.exe'
    if (Test-Path -LiteralPath $vsCmake) {
        $cmake = $vsCmake
        $ctest = Join-Path $tools 'CMake/bin/ctest.exe'
    }
    if (Test-Path -LiteralPath $vsNinja) { $ninja = $vsNinja.Replace('\', '/') }
}

Push-Location $repoRoot
try {
    $cache = Join-Path $BuildDir 'CMakeCache.txt'
    if ($Configure -or $ProtobufPrefix -or $ReleaseDir -or $DeployDir -or -not (Test-Path -LiteralPath $cache)) {
        $arguments = @('-S', '.', '-B', $BuildDir, '-G', 'Ninja', "-DCMAKE_BUILD_TYPE=$Config")
        if ($ninja) { $arguments += "-DCMAKE_MAKE_PROGRAM=$ninja" }
        if ($ProtobufPrefix) { $arguments += "-DCMAKE_PREFIX_PATH=$ProtobufPrefix" }
        if ($ReleaseDir) { $arguments += "-DREMOTE_DEBUGGER_RELEASE_DIR=$ReleaseDir" }
        if ($DeployDir) { $arguments += "-DREMOTE_DEBUGGER_DEPLOY_DIR=$DeployDir" }
        & $cmake @arguments
        if ($LASTEXITCODE -ne 0) { throw "CMake configure failed with exit code $LASTEXITCODE" }
    }
    if ($Config -eq 'Release' -and -not $Target -and -not $Test) { $Target = 'package_release' }
    $arguments = @('--build', $BuildDir, '--parallel', '6')
    if ($Target) { $arguments += @('--target', $Target) }
    & $cmake @arguments
    if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
    if ($Test) {
        & $ctest --test-dir $BuildDir --output-on-failure
        if ($LASTEXITCODE -ne 0) { throw "Tests failed with exit code $LASTEXITCODE" }
    }
} finally {
    Pop-Location
}
