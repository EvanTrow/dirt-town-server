# Builds everything with MSVC x64 and CMake + Ninja, then runs the unit tests.
#   .\build.ps1                 Release build into .\build
#   .\build.ps1 -Config Debug
# Needs Visual Studio (C++ workload) and cmake + ninja on PATH (winget install Kitware.CMake Ninja-build.Ninja).
param([string]$Config = "Release")
$ErrorActionPreference = "Stop"

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { $vs = Get-ChildItem "$env:ProgramFiles\Microsoft Visual Studio\*\*" -Directory | Where-Object { Test-Path "$($_.FullName)\VC\Tools\MSVC" } | Select-Object -First 1 -ExpandProperty FullName }
if (-not $vs) { throw "Visual Studio with the C++ x64 tools was not found." }

$env:PATH = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer;$env:PATH"  # VsDevCmd calls vswhere
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64" | Out-Null

$root = $PSScriptRoot
cmake -S $root -B "$root\build" -G Ninja "-DCMAKE_BUILD_TYPE=$Config" -DCMAKE_CXX_COMPILER=cl
if ($LASTEXITCODE) { throw "cmake configure failed" }
cmake --build "$root\build"
if ($LASTEXITCODE) { throw "build failed" }
& "$root\build\dt_tests.exe" (Get-ChildItem "$root\deploy\*.toml.example").FullName
if ($LASTEXITCODE) { throw "unit tests failed" }
Write-Host "Built: build\steam_api64.dll (server shim), build\version.dll (client mod with the in-game server browser)"
