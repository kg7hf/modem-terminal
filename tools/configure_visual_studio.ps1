# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Generate real Visual Studio projects from the maintained CMake target graph.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$CorePrefix,
    [Parameter(Mandatory)][string]$RadioPrefix,
    [Parameter(Mandatory)][string]$QtPrefix,
    [string]$BuildRoot,
    [string]$VisualStudioInstance,
    [switch]$Tests,
    [string]$ReplayWav,
    [string]$Catch2Source,
    [switch]$Build
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$terminalSource = Split-Path $PSScriptRoot -Parent
if (-not $BuildRoot) { $BuildRoot = Join-Path $terminalSource 'build/vs2022' }
$BuildRoot = [IO.Path]::GetFullPath($BuildRoot)
$CorePrefix = (Resolve-Path -LiteralPath $CorePrefix).Path
$RadioPrefix = (Resolve-Path -LiteralPath $RadioPrefix).Path
$QtPrefix = (Resolve-Path -LiteralPath $QtPrefix).Path
foreach ($dll in 'Qt6Core.dll', 'Qt6Cored.dll', 'Qt6Gui.dll', 'Qt6Guid.dll', 'Qt6Widgets.dll', 'Qt6Widgetsd.dll') {
    if (-not (Test-Path -LiteralPath (Join-Path $QtPrefix "bin/$dll"))) { throw "Missing matching Qt SDK library: $dll" }
}
function Invoke-CMake([string[]]$Arguments) {
    & cmake @Arguments
    if ($LASTEXITCODE -ne 0) { throw "CMake failed ($LASTEXITCODE): $Arguments" }
}
$generator = @('-G', 'Visual Studio 17 2022', '-A', 'x64', '-T', 'v143,version=14.44.35207',
    '-DCMAKE_SYSTEM_VERSION=10.0.26100.0', '-DCMAKE_CONFIGURATION_TYPES=Debug;Release',
    '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>DLL')
if ($VisualStudioInstance) { $generator += "-DCMAKE_GENERATOR_INSTANCE=$VisualStudioInstance" }
$configure = @('-S', $terminalSource, '-B', $BuildRoot) + $generator + @(
    '-DMODEM_TERMINAL_DEVELOPMENT_WORKSPACE=ON',
    '-DMODEM_TERMINAL_BUILD_LEGACY=OFF', '-DMODEM_TERMINAL_BUILD_OPERATOR=ON',
    '-DMODEM_TERMINAL_BUILD_NETWORK=ON', "-DMODEM_TERMINAL_BUILD_TESTS=$($Tests.IsPresent.ToString().ToUpperInvariant())",
    "-DModemCore_DIR=$CorePrefix/lib/cmake/ModemCore", "-DRadioControl_DIR=$RadioPrefix/lib/cmake/RadioControl", "-DCMAKE_PREFIX_PATH=$QtPrefix")
if ($Tests) {
    if (-not $ReplayWav -or -not (Test-Path -LiteralPath $ReplayWav -PathType Leaf)) {
        throw 'Tests requires -ReplayWav naming the installed independent ION2G WAV fixture.'
    }
    $configure += "-DTERMINAL_ST03_ION2G_WAV=$((Resolve-Path -LiteralPath $ReplayWav).Path)"
}
if ($Catch2Source) { $configure += "-DFETCHCONTENT_SOURCE_DIR_CATCH2=$((Resolve-Path -LiteralPath $Catch2Source).Path)" }
Invoke-CMake $configure
if ($Build) {
    foreach ($configuration in 'Debug', 'Release') {
        Invoke-CMake @('--build', $BuildRoot, '--config', $configuration, '--target',
            'modem_terminal', 'modem_terminal_replay', 'terminal_workspace_probe', '--parallel', '2')
    }
    foreach ($configuration in 'Debug', 'Release') {
        $other = if ($configuration -eq 'Debug') { 'Release' } else { 'Debug' }
        & (Join-Path $BuildRoot "bin/$configuration/terminal_workspace_probe.exe") (Join-Path $BuildRoot "bin/$configuration") (Join-Path $BuildRoot "bin/$other")
        if ($LASTEXITCODE -ne 0) { throw "Offline $configuration provider/dependency check failed." }
    }
}
Write-Output "Open $(Join-Path $BuildRoot 'ModemTerminal.sln')"
