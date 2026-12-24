<#
.SYNOPSIS
    Configures, builds, tests and runs NOVA Voxel Engine from any PowerShell window.

.DESCRIPTION
    Loads the Visual Studio x64 developer environment (via vswhere + VsDevCmd.bat) when it is
    not already active, makes sure cmake, ninja and cargo are reachable, then drives the CMake
    presets in CMakePresets.json.

.EXAMPLE
    .\Tools\build.ps1                         # Debug build
    .\Tools\build.ps1 -Config Release -Test   # Release build + all tests
    .\Tools\build.ps1 -Run -RunArgs '--no-vsync'
    .\Tools\build.ps1 -Clean                  # delete build\<config> first, then build
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Debug',
    [switch]$Test,
    [switch]$Run,
    [switch]$Clean,
    [string[]]$RunArgs = @()
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$preset = $Config.ToLowerInvariant()

function Import-VsDevEnvironment {
    if ($env:VSCMD_VER -and (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        return
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) {
        throw "vswhere.exe not found. Install Visual Studio 2022 (17.10+) or 2026, or the Build Tools, with the 'Desktop development with C++' workload."
    }
    $vsPath = & $vswhere -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vsPath) {
        throw "No Visual Studio installation with the MSVC x64 toolset was found."
    }
    $vsDevCmd = Join-Path $vsPath 'Common7\Tools\VsDevCmd.bat'
    Write-Host "Loading MSVC environment from $vsPath"
    # VsDevCmd looks for vswhere.exe on PATH; give it the installer directory.
    $env:PATH = "$(Split-Path -Parent $vswhere);$env:PATH"
    # Windows PowerShell turns any native stderr line into a terminating error under 'Stop';
    # VsDevCmd may print harmless warnings there, so relax that for this one call.
    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $envDump = & cmd.exe /s /c "`"$vsDevCmd`" -arch=x64 -host_arch=x64 -no_logo 2>nul && set"
    }
    finally {
        $ErrorActionPreference = $previousPreference
    }
    if ($LASTEXITCODE -ne 0) {
        throw "VsDevCmd.bat failed (exit code $LASTEXITCODE)."
    }
    foreach ($line in $envDump) {
        if ($line -match '^([^=]+)=(.*)$') {
            [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
        }
    }
}

function Assert-Tool([string]$Name, [string]$Hint) {
    if (-not (Get-Command $Name -ErrorAction SilentlyContinue)) {
        throw "$Name was not found. $Hint"
    }
}

function Invoke-Step([string]$Description, [scriptblock]$Command) {
    Write-Host "==> $Description" -ForegroundColor Cyan
    # Native tools (cmake, git, cargo) write progress to stderr; judge them by exit code only.
    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $Command
    }
    finally {
        $ErrorActionPreference = $previousPreference
    }
    if ($LASTEXITCODE -ne 0) {
        throw "$Description failed (exit code $LASTEXITCODE)."
    }
}

Import-VsDevEnvironment

$cargoBin = Join-Path $env:USERPROFILE '.cargo\bin'
if (-not (Get-Command cargo -ErrorAction SilentlyContinue) -and (Test-Path $cargoBin)) {
    $env:PATH = "$cargoBin;$env:PATH"
}

Assert-Tool 'cl.exe' 'Install the MSVC x64 toolset (Desktop development with C++).'
Assert-Tool 'cmake' 'CMake ships with Visual Studio (C++ CMake tools component) or install it from cmake.org.'
Assert-Tool 'ninja' 'Ninja ships with Visual Studio (C++ CMake tools component).'
Assert-Tool 'cargo' 'Install Rust from https://rustup.rs (stable, x86_64-pc-windows-msvc).'

Push-Location $root
try {
    if ($Clean) {
        $buildDir = Join-Path $root "build\$preset"
        if (Test-Path $buildDir) {
            Write-Host "Removing $buildDir"
            Remove-Item -Recurse -Force $buildDir
        }
    }

    Invoke-Step "Configure ($Config)" { cmake --preset $preset }
    Invoke-Step "Build ($Config)" { cmake --build --preset $preset }

    if ($Test) {
        Invoke-Step "Test ($Config)" { ctest --preset $preset }
    }

    if ($Run) {
        $exe = Join-Path $root "build\$preset\bin\NovaSandbox.exe"
        Invoke-Step 'Run NovaSandbox' { & $exe @RunArgs }
    }
}
finally {
    Pop-Location
}
