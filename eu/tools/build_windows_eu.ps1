# Build the Windows version of Thermic64: Recompiled (EU), for testing.
#
#   powershell -ExecutionPolicy Bypass -File eu\tools\build_windows_eu.ps1 -Rom "C:\path\europe-rom.z64"
#
# The first run needs -Rom. Later runs without it only rebuild the program.
# Pass -Rom again after changing eu\patches or eu\recomp.
#
# Needed on Windows: Git, CMake, Ninja, LLVM (clang-cl), Python 3, Visual Studio
# 2022 Build Tools (C++ workload), WSL with Ubuntu. See eu\WINDOWS.md.
param(
    [string]$Rom = "",
    [string]$Distro = "",
    [string]$BuildDir = "eu\build-windows",
    [int]$Jobs = 0
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))
Set-Location $root

function Invoke-Step([string]$Name, [scriptblock]$Command) {
    Write-Host ""
    Write-Host "=== $Name ==="
    & $Command
    if ($LASTEXITCODE -ne 0) { throw "$Name failed (exit code $LASTEXITCODE)" }
}

# The LLVM installer does not add itself to PATH by default.
if (-not (Get-Command clang-cl -ErrorAction SilentlyContinue)) {
    $llvm = Join-Path $env:ProgramFiles "LLVM\bin"
    if (Test-Path (Join-Path $llvm "clang-cl.exe")) { $env:PATH = "$llvm;$env:PATH" }
}
$missing = @("git", "cmake", "ninja", "clang-cl", "python") |
    Where-Object { -not (Get-Command $_ -ErrorAction SilentlyContinue) }
if ($missing) { throw "missing tools: $($missing -join ', ') (see eu\WINDOWS.md)" }

if (-not (Test-Path "lib\RT64\CMakeLists.txt") -or
    -not (Test-Path "lib\RecompFrontend\recompui\lib\RmlUi\CMakeLists.txt")) {
    Invoke-Step "submodules" { git submodule update --init --recursive }
}

Invoke-Step "submodule patches" { python tools\patch_all.py }

if ($Rom) {
    if (-not (Test-Path -LiteralPath $Rom)) { throw "ROM not found: $Rom" }
    if (-not (Get-Command wsl -ErrorAction SilentlyContinue)) { throw "WSL is not installed (wsl --install -d Ubuntu-24.04)" }
    if (-not $Distro) {
        # wsl -l prints UTF-16; drop the NUL bytes that leaves behind.
        $list = (wsl -l -q) | ForEach-Object { ($_ -replace "`0", "").Trim() } | Where-Object { $_ }
        $Distro = @("Ubuntu-24.04", "Ubuntu") | Where-Object { $list -contains $_ } | Select-Object -First 1
        if (-not $Distro) { throw "no Ubuntu found in WSL; pass -Distro <name> (installed: $($list -join ', '))" }
    }
    $romFull = (Resolve-Path -LiteralPath $Rom).Path -replace '\\', '/'
    $rootFull = $root -replace '\\', '/'
    $wslRom = (wsl -d $Distro -e wslpath -a $romFull).Trim()
    $wslRoot = (wsl -d $Distro -e wslpath -a $rootFull).Trim()
    Invoke-Step "generate from the ROM (WSL: $Distro)" {
        wsl -d $Distro -e bash "$wslRoot/eu/tools/generate_eu_wsl.sh" $wslRom
    }
}
elseif (-not (Test-Path "eu\RecompiledFuncs\funcs.h")) {
    throw "first build: pass your EU dump with -Rom"
}

Invoke-Step "configure" {
    cmake -S eu -B $BuildDir -G Ninja "-DCMAKE_C_COMPILER=clang-cl" "-DCMAKE_CXX_COMPILER=clang-cl" `
        "-DCMAKE_BUILD_TYPE=RelWithDebInfo" "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" `
        "-DPW64_WITH_RUNTIME=ON" "-DPW64_WITH_RECOMPILED=ON" "-DPW64_WITH_FRONTEND=ON" "-DPW64_WITH_PATCHES=ON"
}

$buildArgs = @("--build", $BuildDir, "--target", "Thermic64Recomp")
if ($Jobs -gt 0) { $buildArgs += @("-j", "$Jobs") }
Invoke-Step "build" { cmake @buildArgs }

Write-Host ""
Write-Host "Built: $BuildDir\Thermic64Recomp.exe"
Write-Host "Contains recompiled game code: for your own use, do not pass it on."
